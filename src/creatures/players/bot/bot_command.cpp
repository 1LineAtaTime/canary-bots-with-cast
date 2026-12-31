/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_command.cpp — admin/debug command interface (/cavebot ...)
//
// BOT_NAV_REALISM Phase 11 module split. Compiles into the SAME libbot_engine.so
// as bot_engine.cpp, so /cavebot reload is unchanged. Shared includes, engine-local
// types and the BotEngine class declaration all live in bot_engine_impl.hpp.
//
// Carved out only after tools/botnavsim/module_promote.py reported zero external
// dependencies for this range.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

#include "game/movement/teleport.hpp" // Teleport::getDestPos — tpscan reports where a teleporter actually goes

// ============================================================================
// Command interface (Phase 6)
// ============================================================================

// #255: `[WAKEPROX]` report. `ambient` = awake bots that are neither cast-watched nor pinned --
// the number a test-scope run wants near zero.
std::string BotEngine::wakeProxReport(const WakeProxStats& s, const char* window) const {
	uint32_t awake = 0, cast = 0, pinned = 0, ambient = 0;
	for (const auto& b : bots_) {
		if (!b.active || b.hibernated) continue;
		awake++;
		const auto p = b.getPlayer();
		const bool isCast = p && p->getCastViewerCount() > 0;
		const bool isPinned = s_debugPinned.count(b.guid) > 0;
		cast += isCast ? 1 : 0;
		pinned += isPinned ? 1 : 0;
		ambient += (isCast || isPinned) ? 0 : 1;
	}
	const int64_t nowMs = OTSYS_TIME();
	const int64_t offS = (!s_wakeProximityOn && s_wakeProxOffSinceMs > 0) ? (nowMs - s_wakeProxOffSinceMs) / 1000 : 0;
	// #261: the off-lease countdown. expiresIn = seconds until tick() turns the switch back on.
	const int64_t expS = (!s_wakeProximityOn && s_wakeProxOffUntilMs > 0)
		? std::max<int64_t>(0, (s_wakeProxOffUntilMs - nowMs + 999) / 1000) : 0;
	return fmt::format("[WAKEPROX] wakeproximity={} strict={} lease={}m expiresIn={}s window={} offFor={}s awake={} cast={} "
		"pinned={} ambient={} suppressed prox={}(bots={}) burst={}(events={}) roam={} other={} strictCascade={} "
		"strictParty={} allowed forced={} cascade={} pinned={} bed={}",
		s_wakeProximityOn ? "on" : "off", s_wakeProxStrict ? "on" : "off", s_wakeProximityOn ? 0 : s_wakeProxWindowMin,
		expS, window, offS, awake, cast, pinned, ambient,
		s.prox, s.proxBots.size(), s.burst, s.burstEvents, s.roam, s.other, s.strictCascade, s.strictParty,
		s.forced, s.cascade, s.pinned, s.bed);
}

// #261: every state change of the switch goes through here -- the command, a re-arming `off`, and
// the auto-expiry -- so the off-period summary, the counters and the audit throttle cannot drift
// apart between the paths.
void BotEngine::setWakeProximity(bool on, bool strict, int32_t minutes, const char* why) {
	const int64_t nowMs = OTSYS_TIME();
	if (!on) {
		minutes = std::clamp(minutes, 1, WAKEPROX_MAX_OFF_MIN);
		const bool wasOff = !s_wakeProximityOn;
		if (!wasOff) {
			wakeProxRollWindow();
			s_wakeProxTotal = WakeProxStats {};
			s_wakeProxOffSinceMs = nowMs;
			s_wakeProxAudNext.clear();
		}
		s_wakeProximityOn = false;
		s_wakeProxSettle.clear(); // a new off period: the previous settle window no longer applies
		s_wakeProxStrict = strict;
		s_wakeProxWindowMin = minutes;
		s_wakeProxOffUntilMs = nowMs + static_cast<int64_t>(minutes) * 60000;
		if (wasOff) {
			botlog::debug("[WAKEPROX] lease re-armed: off for {}m more (strict={}) by {}", minutes,
				strict ? "on" : "off", why);
		} else {
			botlog::debug("[WAKEPROX] switch on -> off (lease={}m strict={}) by {}", minutes, strict ? "on" : "off", why);
		}
		return;
	}
	if (s_wakeProximityOn) return;
	wakeProxRollWindow();
	// Closing summary for the whole off period, before the counters stop meaning anything.
	botlog::debug("{}", wakeProxReport(s_wakeProxTotal, "off-period"));
	// Settle window: every bot the proximity loop offered (and we refused) while off wakes only out of
	// view for WAKEPROX_SETTLE_MS (see s_wakeProxSettle). Bots already awake are not in the set.
	s_wakeProxSettle.clear();
	for (uint32_t g : s_wakeProxTotal.proxBots) {
		if (auto idx = guidToIndex_.find(g); idx != guidToIndex_.end() && bots_[idx->second].hibernated) {
			s_wakeProxSettle.insert(g);
		}
	}
	s_wakeProxSettleUntilMs = nowMs + WAKEPROX_SETTLE_MS;
	s_wakeProxSettleHeld60s = 0;
	s_wakeProxSettleHeldBots.clear();
	s_wakeProximityOn = true;
	s_wakeProxStrict = false;
	s_wakeProxOffUntilMs = 0;
	s_wakeProxAudNext.clear();
	botlog::debug("[WAKEPROX] switch off -> on by {}; settle: {} bot(s) suppressed while off wake only out of "
		"view for {}s", why, s_wakeProxSettle.size(), WAKEPROX_SETTLE_MS / 1000);
}

void BotEngine::tickWakeProxExpiry(int64_t nowMs) {
	if (s_wakeProximityOn || s_wakeProxOffUntilMs == 0 || nowMs < s_wakeProxOffUntilMs) return;
	const int64_t offMin = s_wakeProxOffSinceMs > 0 ? (nowMs - s_wakeProxOffSinceMs) / 60000 : 0;
	botlog::warn("[WAKEPROX] AUTO-EXPIRY: the {}m off-lease ran out (off for {}m, strict={}) -- turning wake "
		"proximity back ON. Whoever turned it off never restored it (a killed test runner?); "
		"`wakeproximity off <minutes>` re-arms it.",
		s_wakeProxWindowMin, offMin, s_wakeProxStrict ? "on" : "off");
	setWakeProximity(true, false, 0, "auto-expiry");
}

// #109 scale test: `keepawake on` -- wake the hibernated bots a few per tick (forced, like
// wakeAllHibernatedBots, but spread so ~500 DB loads never land in one dispatcher task), log a 60 s
// line, and expire the lease back to the normal hysteresis.
void BotEngine::tickKeepAwake(int64_t nowMs) {
	if (nowMs >= s_keepAwakeUntilMs) {
		botlog::warn("[KEEPAWAKE] AUTO-EXPIRY after {}m: woken={} refused={} -- bots go back to the normal "
			"hibernation hysteresis", (nowMs - s_keepAwakeSinceMs) / 60000, s_keepAwakeWoken, s_keepAwakeRefused);
		s_keepAwakeUntilMs = 0;
		return;
	}
	uint32_t awake = 0, asleep = 0, wokenNow = 0;
	bool burstOpen = false;
	for (const auto &bot : bots_) {
		if (!bot.active) continue;
		if (!bot.hibernated) {
			++awake;
			continue;
		}
		++asleep;
		if (wokenNow >= KEEPAWAKE_WAKES_PER_TICK) continue;
		if (!burstOpen) {
			beginWakeBurst();
			burstOpen = true;
		}
		s_forceWakeGuid = bot.guid;
		s_proximityWake = false;
		const uint32_t guid = bot.guid;
		const bool ok = wakeBot(guid);
		s_forceWakeGuid = 0;
		if (ok) {
			++s_keepAwakeWoken;
		} else {
			++s_keepAwakeWakeFail;
		}
		++wokenNow; // an attempt counts too: a bot that refuses must not stall the per-tick budget
	}
	if (nowMs - s_keepAwakeLogMs >= 60000) {
		s_keepAwakeLogMs = nowMs;
		botlog::debug("[KEEPAWAKE] on awake={} hibernated={} woken={} wakeFail={} refusedHibernate={} leftMin={}",
			awake, asleep, s_keepAwakeWoken, s_keepAwakeWakeFail, s_keepAwakeRefused,
			(s_keepAwakeUntilMs - nowMs) / 60000);
	}
}

void BotEngine::wakeProxRollWindow() {
	wakeProxAdd(s_wakeProxTotal, s_wakeProx60s);
	s_wakeProx60s = WakeProxStats {};
}

// ============================================================================
// #431: `harness provision <character>;[clear=0|1;][bank=<gp>;]items=<id>x<n>,<id>x<n>,...`
// ============================================================================
// Puts a test-harness character (tools/bottest "Harness One") at a known inventory before a trade test:
// empties its backpack (clear=1, the default; equipment slots are not touched), creates the listed items
// in it (stackables in stacks of at most 100) and sets the bank balance (bank= omitted: unchanged).
// Refused unless the server runs on an allowlisted TEST database (never the production `canary`), the
// character is online, is not a bot and its name starts with "Harness ". The runner verb
// `@srv provision kit=<name>` sends it with a kit from tools/bottest/kits.json.
// Journal: `[HARNESS_PROVISION] ok|partial|refused ...` (the reply is the same line).
namespace {
	// Keep in sync with tools/dbguard.py TEST_DBS (tools/bottest/test_dbguard.py fails if they drift).
	constexpr std::array<std::string_view, 8> kHarnessTestDbs {
		"canary_1525_port", "canary_1525_ctl", "canary_1525_up", "canary_1525_win",
		"canary_1525_cast", "canary_scratch", "canary_test", "canary_smoke",
	};
	constexpr uint16_t kHarnessBackpackId = 2854;   // standard backpack
	constexpr int32_t kHarnessMaxPerItem = 1000;    // per listed item
	constexpr int32_t kHarnessMaxPieces = 40;       // stacks / single items created in all

	std::string harnessLower(std::string s) {
		std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}

	std::string harnessProvision(const std::string& args) {
		auto refuse = [&](const std::string& why) {
			std::string line = fmt::format("[HARNESS_PROVISION] refused why={} args='{}'", why, args);
			botlog::warn("{}", line);
			return line;
		};
		const std::string db = harnessLower(botCsvTrim(g_configManager().getString(MYSQL_DB)));
		if (std::ranges::find(kHarnessTestDbs, std::string_view(db)) == kHarnessTestDbs.end()) {
			return refuse(fmt::format("db_not_test db='{}'", db));
		}
		std::vector<std::string> parts;
		for (size_t at = 0; at <= args.size();) {
			const size_t semi = std::min(args.find(';', at), args.size());
			parts.push_back(botCsvTrim(args.substr(at, semi - at)));
			at = semi + 1;
		}
		const std::string name = parts.empty() ? std::string() : parts[0];
		if (name.empty()) {
			return refuse("usage: harness provision <character>;[clear=0|1;][bank=<gp>;]items=<id>x<n>,...");
		}
		if (harnessLower(name).rfind("harness ", 0) != 0) {
			return refuse("not_harness_character (the name must start with 'Harness ')");
		}
		bool clear = true;
		int64_t bank = -1;
		std::vector<std::pair<uint16_t, int32_t>> kit;
		for (size_t i = 1; i < parts.size(); ++i) {
			const std::string& p = parts[i];
			if (p.empty()) continue;
			if (p.rfind("clear=", 0) == 0) {
				clear = p.substr(6) != "0";
			} else if (p.rfind("bank=", 0) == 0) {
				bank = std::strtoll(p.c_str() + 5, nullptr, 10);
				if (bank < 0) return refuse("bad_bank");
			} else if (p.rfind("items=", 0) == 0) {
				std::istringstream in(p.substr(6));
				std::string tok;
				while (std::getline(in, tok, ',')) {
					tok = botCsvTrim(tok);
					if (tok.empty()) continue;
					unsigned id = 0;
					int n = 0;
					if (std::sscanf(tok.c_str(), "%ux%d", &id, &n) != 2 || id == 0 || id > 0xFFFF || n <= 0 || n > kHarnessMaxPerItem) {
						return refuse(fmt::format("bad_item '{}' (want <id>x<count>, count 1-{})", tok, kHarnessMaxPerItem));
					}
					if (Item::items[static_cast<uint16_t>(id)].id == 0) {
						return refuse(fmt::format("unknown_item {}", id));
					}
					kit.emplace_back(static_cast<uint16_t>(id), n);
				}
			} else {
				return refuse(fmt::format("bad_field '{}'", p));
			}
		}
		int32_t pieces = 0;
		for (const auto& [id, n] : kit) {
			pieces += Item::items[id].stackable ? (n + 99) / 100 : n;
		}
		if (pieces > kHarnessMaxPieces) {
			return refuse(fmt::format("kit_too_big pieces={} max={}", pieces, kHarnessMaxPieces));
		}
		const auto player = g_game().getPlayerByName(name);
		if (!player || player->isRemoved()) {
			return refuse(fmt::format("offline player='{}' (log the character in first)", name));
		}
		if (player->isBotPlayer()) {
			return refuse(fmt::format("is_bot player='{}'", name));
		}

		auto bpItem = player->getInventoryItem(CONST_SLOT_BACKPACK);
		auto bp = bpItem ? bpItem->getContainer() : nullptr;
		bool newBackpack = false;
		if (!bp) {
			if (bpItem) {
				return refuse("backpack_slot_not_a_container");
			}
			const auto fresh = Item::CreateItem(kHarnessBackpackId, 1);
			if (!fresh || g_game().internalPlayerAddItem(player, fresh, false, CONST_SLOT_BACKPACK) != RETURNVALUE_NOERROR) {
				return refuse("no_backpack (creating one failed)");
			}
			bpItem = player->getInventoryItem(CONST_SLOT_BACKPACK);
			bp = bpItem ? bpItem->getContainer() : nullptr;
			if (!bp) {
				return refuse("no_backpack");
			}
			newBackpack = true;
		}

		uint32_t cleared = 0, clearFailed = 0;
		if (clear) {
			const std::vector<std::shared_ptr<Item>> old(bp->getItemList().begin(), bp->getItemList().end());
			for (const auto& it : old) {
				if (g_game().internalRemoveItem(it) == RETURNVALUE_NOERROR) {
					++cleared;
				} else {
					++clearFailed;
				}
			}
		}

		std::string added, failed;
		for (const auto& [id, n] : kit) {
			const bool stackable = Item::items[id].stackable;
			int32_t left = n, got = 0;
			const char* why = nullptr;
			while (left > 0) {
				const int32_t chunk = stackable ? std::min(left, 100) : 1;
				const auto item = Item::CreateItem(id, static_cast<uint16_t>(stackable ? chunk : 0));
				if (!item) {
					why = "create";
					break;
				}
				const ReturnValue rv = g_game().internalAddItem(bp, item, INDEX_WHEREEVER, 0);
				if (rv != RETURNVALUE_NOERROR) {
					why = getReturnMessage(rv);
					break;
				}
				got += chunk;
				left -= chunk;
			}
			if (got > 0) {
				added += fmt::format("{}{}x{}", added.empty() ? "" : ",", id, got);
			}
			if (left > 0) {
				failed += fmt::format("{}{}x{}({})", failed.empty() ? "" : ",", id, left, why ? why : "?");
			}
		}
		const uint64_t bankWas = player->getBankBalance();
		if (bank >= 0) {
			player->setBankBalance(static_cast<uint64_t>(bank));
		}
		const bool ok = failed.empty() && clearFailed == 0;
		std::string line = fmt::format("[HARNESS_PROVISION] {} player='{}' db={} clear={} cleared={}{} newBackpack={} added={} failed={} "
			"bank={} (was {}) backpackSlots={}/{}",
			ok ? "ok" : "partial", player->getName(), db, clear ? 1 : 0, cleared,
			clearFailed ? fmt::format(" clearFailed={}", clearFailed) : std::string(), newBackpack ? 1 : 0,
			added.empty() ? "none" : added, failed.empty() ? "none" : failed, player->getBankBalance(), bankWas,
			bp->size(), bp->capacity());
		if (ok) {
			botlog::debug("{}", line);
		} else {
			botlog::warn("{}", line);
		}
		return line;
	}
} // namespace

std::string BotEngine::executeCommand(const std::string& botName, const std::string& command) {
	// #193/#194 test hook: `partyhunt` replies name the elected leader and the other members
	// (`;`-separated, the initiator excluded) so a scenario can put cameras on them without a journal scan.
	auto partyHuntMemberNames = [this](uint32_t phId, uint32_t selfGuid) -> std::string {
		std::string out;
		if (auto mIt = s_partyHuntMembers.find(phId); mIt != s_partyHuntMembers.end()) {
			for (uint32_t g : mIt->second) {
				if (g == selfGuid) continue;
				auto idx = guidToIndex_.find(g);
				if (idx == guidToIndex_.end()) continue;
				if (!out.empty()) out += ';';
				out += bots_[idx->second].name;
			}
		}
		std::string leader = "?";
		if (auto lIt = s_partyHuntLeaderGuid.find(phId); lIt != s_partyHuntLeaderGuid.end()) {
			if (auto idx = guidToIndex_.find(lIt->second); idx != guidToIndex_.end()) leader = bots_[idx->second].name;
		}
		return fmt::format("leader={} members={}", leader, out.empty() ? std::string("none") : out);
	};
	// `resolve <typed text>`, sent by bot_cavebot.lua: which bot is named at its start, in any case and with or
	// without quotes, and what follows: "<name>\n<rest>". No bot: "\n" and up to ten bots whose name has the first word.
	if (command.rfind("resolve ", 0) == 0) {
		std::string text = command.substr(8);
		const bool quoted = text.starts_with('"');
		if (quoted) {
			text.erase(0, 1);
		}
		const std::string lowered = asLowerCaseString(text);
		const std::string end = quoted ? "\"" : " ";
		const std::string word = lowered.substr(0, lowered.find_first_of(" \""));
		const BotState* found = nullptr;
		std::string similar;
		int similarCount = 0;
		for (const auto& bot : bots_) {
			const std::string name = asLowerCaseString(bot.name);
			if (lowered.starts_with(name) && (lowered.size() == name.size() || lowered.compare(name.size(), 1, end) == 0)
				&& (!found || bot.name.size() > found->name.size())) {
				found = &bot;
			} else if (word.size() >= 3 && name.find(word) != std::string::npos && similarCount++ < 10) {
				similar += "\n" + bot.name;
			}
		}
		if (!found) {
			return "\n" + similar;
		}
		std::string rest = text.size() > found->name.size() ? text.substr(found->name.size() + 1) : "";
		trimString(rest);
		return found->name + "\n" + rest;
	}

	// ---- BOT_TEST_HARNESS Phase 2: `/cavebot audit ...` (global; any botName, incl. "_global") ----
	if (command.size() >= 5 && (command.size() == 5 || command[5] == ' ')) {
		std::string head = command.substr(0, 5);
		std::ranges::transform(head, head.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (head == "audit") {
			return auditCommand(command.size() > 5 ? command.substr(6) : std::string());
		}
	}

	// #91 bot command verbs: `verb <pm:<guid>|party|opcode> <speakerCreatureId> <text>` (bot_verb.cpp).
	// Any botName: the party-channel hook (game.cpp) and the opcode handler (Lua) both pass "_global".
	if (command.rfind("verb ", 0) == 0) {
		return verbCommand(command.substr(5));
	}

	// Global commands — don't need a specific bot
	// #423: `savebase bank <gp>` -- bot_market_funding.lua, right after it funds the bots.
	if (command.rfind("savebase ", 0) == 0) {
		return saveBaseCommand(command.substr(9));
	}
	// #431: test-harness provisioning (test DBs only; see harnessProvision above).
	if (command.rfind("harness provision ", 0) == 0) {
		return harnessProvision(command.substr(std::string_view("harness provision ").size()));
	}
	if (command == "harness" || command.rfind("harness ", 0) == 0) {
		return "usage: harness provision <character>;[clear=0|1;][bank=<gp>;]items=<id>x<n>,... (test DBs only, #431)";
	}
	// #166 test hook: force a gang raid. `gangtest <victim>;<attacker>;<attacker>...`
	if (command.rfind("gangtest ", 0) == 0) {
		return gangForceRaid(command.substr(9));
	}
	// Expert PvP rule matrix on three pinned bots (bot_pvptest.cpp).
	if (command.rfind("pvpmatrix ", 0) == 0) {
		return pvpMatrixCommand(command.substr(10));
	}
	if (command.rfind("pvpmark ", 0) == 0 || command.rfind("fleetest ", 0) == 0 || command.rfind("pvpclear ", 0) == 0 || command.rfind("pvparena ", 0) == 0) {
		return pvpGlobalCommand(command);
	}
	// #69/#70: trade window switch + per-bot price table (bot_trade.cpp):
	// `trade [status|on|off|table <itemId,itemId,...> [bots]]`.
	if (command == "trade" || command.rfind("trade ", 0) == 0) {
		return tradeCommand(command.substr(std::string_view("trade").size()));
	}
	// #451 World Chat team-finding (bot_lfg.cpp): `lfg [on|off|status|hear <player>;<text>|parse <text>|parsecheck]`.
	if (command == "lfg" || command.rfind("lfg ", 0) == 0) {
		return lfgCommand(command.substr(std::string_view("lfg").size()));
	}
	// #6: per-waypoint pass / stuck / skip / teleport ranking (bot_wprank.cpp):
	// `wprank [hunt <script id>|route <town id>|reset|dump]`.
	// #78/#79: `guilds` (status of the bot-guild reconcile) and `guilds rel <botA>;<botB>`.
	if (command == "guilds" || command.rfind("guilds ", 0) == 0) {
		return guildCommand(command.substr(std::string_view("guilds").size()));
	}
	// #67: `seasonhunt` -- the Nightmare Isles portal hunts: open portal, gated scripts, entries (bot_seasonhunt.cpp).
	if (command == "seasonhunt" || command.rfind("seasonhunt ", 0) == 0) {
		return seasonHuntCommand(command.substr(std::string_view("seasonhunt").size()));
	}
	if (command == "wprank" || command.rfind("wprank ", 0) == 0) {
		return wpRankCommand(command.substr(std::string_view("wprank").size()));
	}
	// #277 test hook: `partypos force <sec 0-120>` makes every party/staging placement search answer "no
	// position" for that long (0 = off); `partypos status` lists the members waiting for one;
	// `partypos probe <bot>|x,y,z` is read-only: what the search answers at a tile, and whether the old
	// code would have returned that tile although it is unsafe.
	if (command == "partypos" || command.rfind("partypos ", 0) == 0) {
		const int64_t now = OTSYS_TIME();
		const std::string arg = command.size() > 9 ? command.substr(9) : "status";
		int sec = 0;
		if (std::sscanf(arg.c_str(), "force %d", &sec) == 1) {
			sec = std::clamp(sec, 0, 120);
			s_partyPosForceUntilMs = sec > 0 ? now + sec * 1000LL : 0;
			botlog::debug("[PARTY_POS] force {}s", sec);
			return fmt::format("partypos force={}s", sec);
		}
		if (arg.rfind("probe ", 0) == 0) {
			const size_t bar = arg.find('|');
			int x = 0, y = 0, z = 0;
			if (bar == std::string::npos || std::sscanf(arg.c_str() + bar + 1, "%d,%d,%d", &x, &y, &z) != 3) {
				return "usage: partypos probe <bot>|x,y,z";
			}
			const std::string name = arg.substr(6, bar - 6);
			for (auto& b : bots_) {
				if (strcasecmp(b.name.c_str(), name.c_str()) != 0) continue;
				const Position c(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
				std::unordered_set<uint64_t> reserved;
				const Position p = chooseSafePartyFollowPos(b, c, reserved);
				return fmt::format("partypos probe ({},{},{}) centerUnsafe={} -> {} (old code: {})", x, y, z,
					isUnsafeWakeTile(b, c) ? 1 : 0, p.x ? fmt::format("({},{},{})", p.x, p.y, p.z) : std::string("no position"),
					p.x ? "same" : "the center");
			}
			return fmt::format("partypos: bot '{}' not found", name);
		}
		std::string out = fmt::format("partypos: forceLeft={}s waiting={}",
			std::max<int64_t>(0, (s_partyPosForceUntilMs - now) / 1000), s_partyPosWait.size());
		for (const auto& [g, w] : s_partyPosWait) {
			out += fmt::format(" [{} site={} waitedMs={} tries={}]", g, w.site, now - w.sinceMs, w.tries);
		}
		return out;
	}
	// #166: bot-to-bot yield, runtime A/B switch (default on; resets to on at every engine load).
	// #267: `botyield detour on|off` -- off = the detour guard only measures ([BOT_DETOUR] taken ...
	// hold=off) and every detour is walked, as before; the A/B arms of one binary.
	if (command == "botyield detour on" || command == "botyield detour off") {
		s_botDetourHold = command == "botyield detour on";
		return fmt::format("botyield={} detourHold={}", s_botYieldEnabled ? "on" : "off", s_botDetourHold ? "on" : "off");
	}
	// #490: `botyield party on|off` -- off = party-hunt followers never step aside (the pre-#490 rule).
	if (command == "botyield party on" || command == "botyield party off") {
		s_botYieldParty = command == "botyield party on";
		return fmt::format("botyield={} partyYield={}", s_botYieldEnabled ? "on" : "off", s_botYieldParty ? "on" : "off");
	}
	if (command == "botyield on" || command == "botyield off" || command == "botyield status" || command == "botyield") {
		if (command == "botyield on") s_botYieldEnabled = true;
		if (command == "botyield off") s_botYieldEnabled = false;
		return fmt::format("botyield={} detourHold={} partyYield={} holds={} waits={}", s_botYieldEnabled ? "on" : "off",
			s_botDetourHold ? "on" : "off", s_botYieldParty ? "on" : "off", s_yieldHoldUntil.size(), s_yieldWaitUntil.size());
	}
	// The residents of the starter islands.
	if (command == "resident" || command.rfind("resident ", 0) == 0) {
		return residentCommand(command.size() > 9 ? command.substr(9) : std::string());
	}
	// How many of their turns bots use in fights. `efficiency [status|reset|set <area> <percent>|off]`.
	// `<bot> efficiency <percent>|off` is the bot's own command, further down.
	if (command == "efficiency" || (command.rfind("efficiency ", 0) == 0 && command.size() > 11 && command != "efficiency off" && !std::isdigit(static_cast<unsigned char>(command[11])))) {
		return efficiencyCommand(command.size() > 11 ? command.substr(11) : std::string());
	}
	// Targets that run away or hide. `runaway [status|on|off|reset]`; off = the behaviour before it.
	if (command == "runaway" || command.rfind("runaway ", 0) == 0) {
		return runawayCommand(command.size() > 8 ? command.substr(8) : std::string("status"));
	}
	// Team hunts of bots only, everybody opens the bodies. off = only the leader does, as before.
	if (command == "teamloot" || command.rfind("teamloot ", 0) == 0) {
		return teamLootCommand(command.size() > 9 ? command.substr(9) : std::string("status"));
	}
	// #101: per-bot cost watchdog. `botcost [status]` = counters + last window line; `botcost act on|off` =
	// runtime switch for relocate / rotate out (default off; resets to off at every engine load). #395:
	// `botcost buckets on|off` = A/B switch for the per-call cost buckets (default on; resets at engine load).
	if (command == "botcost" || command.rfind("botcost ", 0) == 0) {
		return botCostCommand(command.substr(std::string_view("botcost").size()));
	}
	// #284: hibernated-position flush: `posflush [status|on|off|now|dump [n]]`.
	if (command == "posflush" || command.rfind("posflush ", 0) == 0) {
		return positionFlushCommand(command.substr(std::string_view("posflush").size()));
	}
	// #275: in-view guard, runtime A/B switch (default on; resets to on at every engine load). Off =
	// the pre-#275 wake/hibernate model; the [INVIEW] counters run in both arms. See s_inViewGuardOn.
	if (command == "inview" || command.rfind("inview ", 0) == 0) {
		return inViewCommand(command.substr(std::string_view("inview").size()));
	}
	// #260: z-aware wake proximity, runtime A/B switch (default on; resets at every engine load). The
	// Lua monitor polls `wakez status` (bot_hibernation.lua) and parses "wakez=on|off" from the reply.
	if (command == "wakez" || command == "wakez status" || command == "wakez on" || command == "wakez off") {
		if (command == "wakez on" || command == "wakez off") {
			const bool on = command == "wakez on";
			if (on != s_wakeZRuleOn) {
				s_wakeZRuleOn = on;
				botlog::debug("[WAKEZ] switch -> {}", on ? "on" : "off");
			}
		}
		const uint64_t c = s_wakeZBurstCand, k = s_wakeZBurstSkipped;
		// #386: landing re-check counters (cumulative since engine load).
		return fmt::format("wakez={} burst cand={} zskip={} ({}%) | landing reject={} alt={} hold={} kept={} | Lua monitor: "
			"[BotHibernation] ... wakez= zheld=",
			s_wakeZRuleOn ? "on" : "off", c, k, c ? (k * 100 / c) : 0, s_wakeZLandingReject, s_wakeZLandingAlt,
			s_wakeZLandingHeld, s_wakeZLandingKept);
	}
	// #303: cast-camera budget for the proximity bias, runtime switch (default on, cap 20, window
	// 600 s; resets at every engine load). See s_proxCamCapOn.
	if (command == "proxcam" || command.rfind("proxcam ", 0) == 0) {
		std::istringstream in(command.substr(std::string_view("proxcam").size()));
		std::string verb;
		in >> verb;
		int64_t n = -1;
		if (verb == "on" || verb == "off") {
			s_proxCamCapOn = verb == "on";
		} else if (verb == "cap" && (in >> n) && n >= 0 && n <= 1000) {
			s_proxCamCap = static_cast<int32_t>(n);
		} else if (verb == "window" && (in >> n) && n >= 10 && n <= 86400) {
			s_proxCamWindowMs = n * 1000;
		} else if (!verb.empty() && verb != "status") {
			return "usage: proxcam on | off | cap <0-1000> | window <10-86400 s> | status";
		}
		if (verb != "status" && !verb.empty()) {
			botlog::debug("[PROXCAM] switch on={} cap={} window={}s", s_proxCamCapOn ? 1 : 0, s_proxCamCap,
				s_proxCamWindowMs / 1000);
		}
		const int64_t now = OTSYS_TIME();
		std::string out = fmt::format("proxcam on={} cap={} window={}s cams_now={} wakeprox={} (off = cameras attract nobody)",
			s_proxCamCapOn ? 1 : 0, s_proxCamCap, s_proxCamWindowMs / 1000, s_anchorCamCount,
			s_wakeProximityOn ? "on" : "off");
		for (const auto& [cam, b] : s_proxCamBudget) {
			if (now - b.windowStartMs >= s_proxCamWindowMs) continue;
			const auto cp = g_game().getPlayerByID(cam);
			out += fmt::format(" [{} bots={} left={}s]", cp ? cp->getName() : std::to_string(cam), b.bots.size(),
				(s_proxCamWindowMs - (now - b.windowStartMs)) / 1000);
		}
		return out;
	}
	// #255: test-scope wake switch (default on = the unchanged model; resets to on at every engine
	// load). `off` = only explicit wakes (cast camera by name, /cavebot wake, probe on, pins, party
	// of an allowed bot, bed timers); see s_wakeProximityOn in bot_engine_impl.hpp.
	// #261: `wakeproximity off [strict] [<minutes>]` (either order). Every `off` is a lease of
	// <minutes> (default WAKEPROX_DEFAULT_OFF_MIN) that tick() expires back to on; repeating `off`
	// while off re-arms the lease (and sets strict) without resetting the off-period counters.
	if (command == "wakeproximity" || command.rfind("wakeproximity ", 0) == 0) {
		std::istringstream in(command.substr(std::string_view("wakeproximity").size()));
		std::string verb, tok;
		in >> verb;
		if (verb.empty()) verb = "status";
		bool strict = false;
		int32_t minutes = WAKEPROX_DEFAULT_OFF_MIN;
		std::string bad;
		while (in >> tok) {
			if (verb == "off" && tok == "strict") {
				strict = true;
			} else if (verb == "off" && !tok.empty() && std::ranges::all_of(tok, [](unsigned char c) { return std::isdigit(c); })
			           && tok.size() <= 5) {
				minutes = std::stoi(tok);
			} else {
				bad = tok;
			}
		}
		if ((verb != "on" && verb != "off" && verb != "status") || !bad.empty()
		    || minutes < 1 || minutes > WAKEPROX_MAX_OFF_MIN) {
			return fmt::format("usage: wakeproximity on | off [strict] [<minutes 1-{}>, default {}] | status{}",
				WAKEPROX_MAX_OFF_MIN, WAKEPROX_DEFAULT_OFF_MIN, bad.empty() ? "" : fmt::format(" (unknown `{}`)", bad));
		}
		if (verb == "on") setWakeProximity(true, false, 0, "command");
		if (verb == "off") setWakeProximity(false, strict, minutes, "command");
		WakeProxStats shown = s_wakeProxTotal;
		if (!s_wakeProximityOn) wakeProxAdd(shown, s_wakeProx60s); // include the open 60s window
		std::string out = wakeProxReport(shown, s_wakeProximityOn ? "last-off-period" : "since-off");
		if (!s_wakeProximityOn) {
			out += " | already-awake bots are not put to sleep: `/cavebot hibernateall` for a clean floor";
		}
		return out;
	}
	// #109 scale test: hold every active bot awake (see s_keepAwakeUntilMs). Lease in minutes.
	if (command == "keepawake" || command.rfind("keepawake ", 0) == 0) {
		std::istringstream in(command.substr(std::string_view("keepawake").size()));
		std::string verb, tok;
		in >> verb;
		if (verb.empty()) verb = "status";
		int32_t minutes = KEEPAWAKE_DEFAULT_MIN;
		if (in >> tok) {
			if (verb != "on" || tok.size() > 4 || !std::ranges::all_of(tok, [](unsigned char c) { return std::isdigit(c); })) {
				verb = "bad";
			} else {
				minutes = std::stoi(tok);
			}
		}
		if ((verb != "on" && verb != "off" && verb != "status") || minutes < 1 || minutes > KEEPAWAKE_MAX_MIN) {
			return fmt::format("usage: keepawake on [<minutes 1-{}>, default {}] | off | status", KEEPAWAKE_MAX_MIN,
				KEEPAWAKE_DEFAULT_MIN);
		}
		const int64_t now = OTSYS_TIME();
		if (verb == "on") {
			if (s_keepAwakeUntilMs == 0) {
				s_keepAwakeSinceMs = now;
				s_keepAwakeWoken = s_keepAwakeWakeFail = s_keepAwakeRefused = 0;
				s_keepAwakeLogMs = 0;
			}
			s_keepAwakeUntilMs = now + static_cast<int64_t>(minutes) * 60000;
			botlog::warn("[KEEPAWAKE] ON for {}m: every active bot is woken and no ambient path hibernates one", minutes);
		} else if (verb == "off" && s_keepAwakeUntilMs != 0) {
			botlog::warn("[KEEPAWAKE] OFF after {}m: woken={} refused={} -- normal hibernation hysteresis again",
				(now - s_keepAwakeSinceMs) / 60000, s_keepAwakeWoken, s_keepAwakeRefused);
			s_keepAwakeUntilMs = 0;
		}
		uint32_t awake = 0, asleep = 0;
		for (const auto &bot : bots_) {
			if (!bot.active) continue;
			bot.hibernated ? ++asleep : ++awake;
		}
		return fmt::format("[KEEPAWAKE] {} awake={} hibernated={} woken={} wakeFail={} refusedHibernate={} leftMin={}",
			s_keepAwakeUntilMs != 0 ? "on" : "off", awake, asleep, s_keepAwakeWoken, s_keepAwakeWakeFail,
			s_keepAwakeRefused, s_keepAwakeUntilMs != 0 ? (s_keepAwakeUntilMs - now) / 60000 : 0);
	}
	// An explicit operator choice wins over debug isolation's restore latch (#124 review 3): turning
	// isolation off must not overturn a `schedule on|off` given while it was on.
	if (command == "schedule on") {
		schedulerEnabled_ = true;
		debugIsolateStoppedScheduler_ = false;
		return "Population scheduler enabled.";
	}
	if (command == "schedule off") {
		schedulerEnabled_ = false;
		debugIsolateStoppedScheduler_ = false;
		return "Population scheduler disabled (manual control only).";
	}
	// Debug isolation (#124): only pinned bots may exist/act. `reload debug,...` issues `on` after
	// pinning its targets; `reload debug off` issues `off`. See bot_engine_impl.hpp.
	if (command == "debugisolate on") {
		if (s_debugPinned.empty()) {
			// #124 review: isolation with nothing pinned would refuse every bot and the sweep would
			// empty the server, with no pinned bot left to recover through.
			botlog::warn("[DEBUG_ISOLATE] refused ON: no pinned bot");
			return "[DEBUG_ISOLATE] refused: no bot is pinned (pin the debug bots first)";
		}
		if (!debugIsolate_) {
			debugIsolateStoppedScheduler_ = schedulerEnabled_; // give it back on OFF (#124 review 2)
		}
		debugIsolate_ = true;
		schedulerEnabled_ = false; // isolation implies manual control; the scheduler would only be refused
		const uint32_t n = debugIsolateSweep("debugisolate on");
		const std::string msg = fmt::format("[DEBUG_ISOLATE] ON: pinned={} despawned={} active={}",
			s_debugPinned.size(), n, countActiveBots());
		botlog::debug("{}", msg);
		return msg;
	}
	if (command == "debugisolate off") {
		return debugIsolateTurnOff("command");
	}
	if (command == "debugisolate status") {
		return fmt::format("[DEBUG_ISOLATE] {} pinned={} active={} despawned_total={} refused_total={}",
			debugIsolate_ ? "ON" : "OFF", s_debugPinned.size(), countActiveBots(),
			debugIsolateDespawned_, debugIsolateRefused_);
	}
	// bed-logout counters, pending walks and every offline bot a bed names.
	if (command == "schedule beds") {
		return bedLogoutStatus();
	}
	if (command == "schedule status") {
		const int32_t total = static_cast<int32_t>(countTotalBots());
		const bool todOn = g_configManager().getBoolean(BOT_POPULATION_TIME_OF_DAY);
		const BotPopulationTarget t = botPopulationTarget(static_cast<uint32_t>(total));
		return fmt::format("Scheduler: {} | time-of-day: {} | Time: {:02d}:{:02d}{} | curve {}% floor {} | Target: {} | Active: {} / {}", schedulerEnabled_ ? "ON" : "OFF", todOn ? "ON" : "OFF (target = every loaded bot)", t.hour, t.minute, t.fakeHour ? " (fake)" : "", t.pct, t.floor, todOn ? t.target : total, countActiveBots(), total)
			+ " | beds: " + bedLogoutCounters(); //
	}
	// Test hook: `schedule hour <0-23>` pins a fake hour for the time-of-day curve, `schedule hour off`
	// gives the wall clock back. Runtime only (resets with the engine); no effect while the curve is off.
	if (command.rfind("schedule hour", 0) == 0) {
		const std::string arg = command.size() > 14 ? command.substr(14) : "";
		if (arg == "off" || arg.empty()) {
			s_popFakeHour = -1;
		} else if (arg.find_first_not_of("0123456789") == std::string::npos && arg.size() <= 2 && std::stoi(arg) < 24) {
			s_popFakeHour = std::stoi(arg);
		} else {
			return "usage: schedule hour <0-23>|off";
		}
		const BotPopulationTarget t = botPopulationTarget(countTotalBots());
		botlog::debug("[BOT_POP] fake hour {} -> pct={} target={} (time-of-day {})", s_popFakeHour < 0 ? std::string("off") : std::to_string(s_popFakeHour), t.pct, t.target, g_configManager().getBoolean(BOT_POPULATION_TIME_OF_DAY) ? "on" : "off");
		return fmt::format("[BOT_POP] fake hour {} | {:02d}:{:02d} pct={} target={} floor={}", s_popFakeHour < 0 ? std::string("off") : std::to_string(s_popFakeHour), t.hour, t.minute, t.pct, t.target, t.floor);
	}

	// ---- BOT_CSV Milestone 2: authored-data editors + file-reading viewers ----
	// These carry what bot_cavebot.lua's 46 direct db.query sites used to do. Checked
	// early and by exact "csv" prefix so they cannot shadow a bot name.
	{
		std::string csvReply;
		if (handleCsvEditCommand(command, csvReply) || handleCsvViewCommand(command, csvReply)
		    || handleCsvPositionsCommand(command, csvReply)
		    || handleCsvCheckCommand(command, csvReply)) {
			return csvReply;
		}
	}

	// ---- BOT_CSV: canonical authored-data dump (the MySQL->CSV parity gate) ----
	// /cavebot <anybot> datadump <tag>  — writes data/bot/dumps/<tag>.txt (gitignored).
	// Migration scaffolding: capture a dump on the MySQL loaders, then again on the CSV
	// loaders, and diff. buildAuthoredDataDump() must NOT be edited between the two
	// captures — identical serialization code on both sides is the whole point.
	if (command.substr(0, 8) == "datadump") {
		std::string tag = command.size() > 9 ? command.substr(9) : "";
		tag.erase(std::remove_if(tag.begin(), tag.end(),
			[](char c) { return !std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-'; }),
			tag.end());
		if (tag.empty()) {
			tag = "dump";
		}
		std::error_code ec;
		std::filesystem::create_directories("data/bot/dumps", ec);
		const std::string path = fmt::format("data/bot/dumps/{}.txt", tag);
		const std::string dump = buildAuthoredDataDump();
		std::string err;
		if (!botCsvAtomicWrite(path, dump, err)) {
			return fmt::format("datadump FAILED: {}", err);
		}
		return fmt::format("Dumped {} bytes to {} (scripts={} poiTowns={} routeTowns={} equip={}).",
			dump.size(), path, huntScripts_.size(), cityPOIs_.size(), cityRouteGraphs_.size(),
			equipmentData_.size());
	}

	// ---- proximity: on-demand liveness diagnostic ----
	// Same output as the 60s periodic [PROXIMITY] log. Useful when the user wants
	// an immediate snapshot without waiting for the next periodic emission.
	if (command == "proximity") {
		return buildProximityReport();
	}

	// ---- population: on-demand per-town bot count by state ----
	if (command == "population") {
		// Append the tick-phase histogram (Phase 1 acceptance signal) to the population report.
		return buildPopulationReport() + "\n" + buildTickPhaseHistogram();
	}

	// ---- pathtest: BOT_NAV_REALISM Phase 2 parity gate. Runs N random queries from an
	// awake bot's position through BOTH the stock server pathfinder and the pathcore kernel
	// (at mask=0 for parity, and mask=3 to measure jitter route inflation). Logs a summary. ----
	if (command == "pathtest" || command.substr(0, 9) == "pathtest ") {
		int queries = 60;
		if (command.size() > 9) {
			try { queries = std::clamp(std::stoi(command.substr(9)), 1, 500); } catch (...) {}
		}
		// Pick an awake bot as the creature/context for canWalkTo + getTileWalkCost.
		std::shared_ptr<Player> ctx;
		Position start;
		for (auto& b : bots_) {
			if (b.active && !b.hibernated) {
				if (auto p = b.getPlayer()) { ctx = p; start = b.currentPos; break; }
			}
		}
		if (!ctx) {
			return "pathtest: no awake bot available as pathfinding context (wake one near you first).";
		}
		FindPathParams fpp;
		fpp.fullPathSearch = true;
		fpp.clearSight = false;
		fpp.allowDiagonal = true;
		fpp.keepDistance = false;
		fpp.maxSearchDist = PATH_MAX_DIST;
		fpp.minTargetDist = 0;
		fpp.maxTargetDist = 3;

		int valid = 0, parity = 0, kernelOnlyFail = 0, serverOnlyFail = 0, bothFail = 0;
		int64_t sumServerLenPaired = 0, sumKernelJitterLen = 0, jitterSamples = 0, sumAbsDiff = 0;
		for (int i = 0; i < queries; i++) {
			// random walkable target within ~10-30 tiles, same z
			Position tgt = start;
			tgt.x = static_cast<uint16_t>(static_cast<int>(start.x) + uniform_random(-30, 30));
			tgt.y = static_cast<uint16_t>(static_cast<int>(start.y) + uniform_random(-30, 30));
			// Skip targets within maxTargetDist of start: the kernel legitimately returns an EMPTY
			// path there (start already satisfies the target predicate), which botJitterPath reports
			// as failure while the server reports success — a false kernelOnlyFail (Opus review).
			if (std::max(Position::getDistanceX(start, tgt), Position::getDistanceY(start, tgt)) <= fpp.maxTargetDist) {
				continue;
			}
			if (!g_game().map.canWalkTo(ctx, tgt)) {
				continue;
			}
			valid++;
			std::vector<Direction> serverDirs, kernel0Dirs, kernel3Dirs;
			bool sOk = g_game().map.getPathMatchingCond(ctx, tgt, serverDirs, FrozenPathingConditionCall(tgt), fpp);
			bool k0Ok = botJitterPath(ctx, start, tgt, fpp, botNavSeed(ctx->getGUID()), 0, kernel0Dirs);
			bool k3Ok = botJitterPath(ctx, start, tgt, fpp, botNavSeed(ctx->getGUID()), 3, kernel3Dirs);
			if (sOk && k0Ok) {
				int diff = std::abs(static_cast<int>(serverDirs.size()) - static_cast<int>(kernel0Dirs.size()));
				sumAbsDiff += diff;
				if (diff <= 1) parity++;
				// Pair the jitter numerator/denominator over the SAME queries (k3 succeeded), else a
				// mask-3 budget failure would subtract a superset sum → negative inflation (Opus review).
				if (k3Ok) {
					sumKernelJitterLen += static_cast<int64_t>(kernel3Dirs.size());
					sumServerLenPaired += static_cast<int64_t>(serverDirs.size());
					jitterSamples++;
				}
			} else if (sOk && !k0Ok) {
				kernelOnlyFail++;
			} else if (!sOk && k0Ok) {
				serverOnlyFail++;
			} else {
				bothFail++;
			}
		}
		int comparable = parity + (valid - parity - kernelOnlyFail - serverOnlyFail - bothFail);
		double parityPct = comparable > 0 ? 100.0 * parity / comparable : 0.0;
		double avgDiff = comparable > 0 ? static_cast<double>(sumAbsDiff) / comparable : 0.0;
		double jitterInflationPct = (sumServerLenPaired > 0)
			? 100.0 * (static_cast<double>(sumKernelJitterLen) - static_cast<double>(sumServerLenPaired)) / static_cast<double>(sumServerLenPaired)
			: 0.0;
		std::string report = fmt::format(
			"[PATHTEST] queries={} valid={} comparable={} parity(len-diff<=1)={} ({:.1f}%) avgLenDiff={:.2f} "
			"| kernelOnlyFail={} serverOnlyFail={} bothFail={} | jitterLenInflation={:.1f}% (n={})",
			queries, valid, comparable, parity, parityPct, avgDiff,
			kernelOnlyFail, serverOnlyFail, bothFail, jitterInflationPct, jitterSamples);
		botlog::debug("{}", report);
		return report;
	}

	// ---- pathbench: cost of the jitter kernel, per pathfinding call ----
	//
	// This answers the question the plan wanted a whole-server CPU A/B for: is the
	// bot_pathcore kernel (binary heap + hash map) more expensive than the server's
	// SIMD open-set scan, and what does mask>0 add on top? A server-wide A/B cannot
	// answer it here — the debug awake cap is 5-10 bots in one city, far too few for
	// a CPU delta to clear the noise floor, and the earlier attempt to run one at ~350
	// awake bots produced an invalid result (unequal arms). Measuring per call needs
	// one awake bot and isolates the kernel from every other bot subsystem.
	//
	// Fairness: targets are chosen once and all three variants walk the SAME list, and
	// a warm-up pass runs first so tile-cache warmth is not credited to whoever ran
	// first. Timing is monotonic (botMonoUs).
	if (command == "pathbench" || command.substr(0, 10) == "pathbench ") {
		int queries = 200;
		if (command.size() > 10) {
			// #224: max 400 (was 2000): the whole benchmark (warm-up + 3 variants) runs inside one tick.
			try { queries = std::clamp(std::stoi(command.substr(10)), 10, 400); } catch (...) {}
		}
		std::shared_ptr<Player> ctx;
		Position start;
		for (auto& b : bots_) {
			if (b.active && !b.hibernated) {
				if (auto p = b.getPlayer()) { ctx = p; start = b.currentPos; break; }
			}
		}
		if (!ctx) {
			return "pathbench: no awake bot available as pathfinding context (wake one first).";
		}

		FindPathParams fpp;
		fpp.fullPathSearch = true;
		fpp.clearSight = false;
		fpp.allowDiagonal = true;
		fpp.keepDistance = false;
		fpp.maxSearchDist = PATH_MAX_DIST;
		fpp.minTargetDist = 0;
		fpp.maxTargetDist = 3;

		std::vector<Position> targets;
		for (int attempts = 0; attempts < queries * 25 && static_cast<int>(targets.size()) < queries; attempts++) {
			Position tgt = start;
			tgt.x = static_cast<uint16_t>(static_cast<int>(start.x) + uniform_random(-30, 30));
			tgt.y = static_cast<uint16_t>(static_cast<int>(start.y) + uniform_random(-30, 30));
			if (std::max(Position::getDistanceX(start, tgt), Position::getDistanceY(start, tgt)) <= fpp.maxTargetDist) {
				continue;
			}
			if (!g_game().map.canWalkTo(ctx, tgt)) {
				continue;
			}
			targets.push_back(tgt);
		}
		if (targets.empty()) {
			return "pathbench: no reachable targets around the context bot.";
		}

		const uint32_t seed = botNavSeed(ctx->getGUID());
		auto runServer = [&]() {
			int ok = 0;
			const int64_t t0 = botMonoUs();
			for (const auto& t : targets) {
				std::vector<Direction> d;
				if (g_game().map.getPathMatchingCond(ctx, t, d, FrozenPathingConditionCall(t), fpp)) ok++;
			}
			return std::make_pair(botMonoUs() - t0, ok);
		};
		auto runKernel = [&](int32_t mask) {
			int ok = 0;
			const int64_t t0 = botMonoUs();
			for (const auto& t : targets) {
				std::vector<Direction> d;
				if (botJitterPath(ctx, start, t, fpp, seed, mask, d)) ok++;
			}
			return std::make_pair(botMonoUs() - t0, ok);
		};

		runServer();               // warm-up: pay tile-cache costs before anything is timed
		auto [usSrv, okSrv] = runServer();
		auto [usK0, okK0] = runKernel(0);
		auto [usK3, okK3] = runKernel(3);

		const auto n = static_cast<double>(targets.size());
		const double perSrv = usSrv / n, perK0 = usK0 / n, perK3 = usK3 / n;
		std::string report = fmt::format(
			"[PATHBENCH] n={} | server={:.1f}us/call ok={} | kernel mask=0 {:.1f}us/call ok={} ({:+.0f}% vs server) "
			"| kernel mask=3 {:.1f}us/call ok={} ({:+.0f}% vs mask=0)",
			targets.size(), perSrv, okSrv, perK0, okK0,
			perSrv > 0 ? 100.0 * (perK0 - perSrv) / perSrv : 0.0,
			perK3, okK3,
			perK0 > 0 ? 100.0 * (perK3 - perK0) / perK0 : 0.0);
		botlog::debug("{}", report);
		return report;
	}

	// ---- dumpnav: BOT_NAV_REALISM Phase 3. Snapshot a region's bot-walkability +
	// FC/teleport/PZ/door flags + walk cost into a binary NavDump for the offline
	// simulator (tools/botnavsim). Syntax: dumpnav x1,y1,x2,y2,z1,z2 ----
	// #140: `dumpnav world [file]` -- the WHOLE map as a sparse v3 dump (no tile materialised), for
	// tools/botnavsim `poiroutes`. A tick-sliced admin job: the result arrives via `zjob`.
	if (command == "dumpnav world" || command.substr(0, 14) == "dumpnav world ") {
		std::string path = command.size() > 14 ? command.substr(14) : std::string("navdump_world.bin");
		if (path.empty() || path.find('/') != std::string::npos || path.find("..") != std::string::npos) {
			return "dumpnav world: give a plain file name (written to the server's working directory)";
		}
		return navDumpWorldStart(path);
	}
	if (command.substr(0, 8) == "dumpnav ") {
		int x1, y1, x2, y2, z1, z2;
		if (std::sscanf(command.c_str() + 8, "%d,%d,%d,%d,%d,%d", &x1, &y1, &x2, &y2, &z1, &z2) != 6) {
			return "dumpnav: syntax is 'dumpnav x1,y1,x2,y2,z1,z2'";
		}
		if (x2 < x1) std::swap(x1, x2);
		if (y2 < y1) std::swap(y1, y2);
		if (z2 < z1) std::swap(z1, z2);
		// Bound the region so a fat-fingered range can't OOM the box.
		if ((x2 - x1) > 400 || (y2 - y1) > 400 || (z2 - z1) > 15) {
			return "dumpnav: region too large (max 400x400x16).";
		}
		// canWalkTo needs a creature context; use any awake bot (matches what the
		// kernel's server adapter sees). Wake one first if none are awake.
		std::shared_ptr<Player> ctx;
		for (auto& b : bots_) {
			if (b.active && !b.hibernated) {
				if (auto p = b.getPlayer()) { ctx = p; break; }
			}
		}
		if (!ctx) {
			return "dumpnav: no awake bot as context (wake one first).";
		}
		botnav::NavDump dump;
		dump.x1 = x1; dump.y1 = y1; dump.z1 = z1;
		dump.x2 = x2; dump.y2 = y2; dump.z2 = z2;
		dump.allocate();
		uint32_t walkable = 0, fc = 0;
		for (int z = z1; z <= z2; z++) {
			for (int y = y1; y <= y2; y++) {
				for (int x = x1; x <= x2; x++) {
					Position pos(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
					const auto& tile = g_game().map.getTile(pos.x, pos.y, pos.z);
					if (!tile) {
						continue; // leave flags=0 (no ground)
					}
					botnav::NavTile& nt = dump.tiles[dump.index(x, y, z)];
					if (tile->getGround()) {
						nt.flags |= botnav::NAV_HAS_GROUND;
					}
					if (tile->hasFlag(TILESTATE_FLOORCHANGE)) {
						nt.flags |= botnav::NAV_FLOORCHANGE;
					}
					if (tile->hasFlag(TILESTATE_TELEPORT)) {
						nt.flags |= botnav::NAV_TELEPORT;
					}
					if (tile->hasFlag(TILESTATE_PROTECTIONZONE)) {
						nt.flags |= botnav::NAV_PROTECTIONZONE;
					}
					// v2: closed (openable) doors — the runtime opens these, so the
					// offline sim must treat them as walkable-at-extra-cost instead
					// of walls (a v1 dump baked castle/prison interiors shut, which
					// hid every stair behind a door from the multi-floor gate).
					if (const auto* tileItems = tile->getItemList()) {
						auto& doorTable = getDoorTable();
						for (const auto& item : *tileItems) {
							const uint16_t did = item->getID();
							// #341: key-LOCKED doors included -- key_door.lua opens them for bots,
							// like the world dump and the flood bitmap.
							if (doorTable.find(did) != doorTable.end()) {
								nt.flags |= botnav::NAV_DOOR;
								if (doorKind(did) == BotDoorKind::LEVEL) {
									nt.flags |= botnav::NAV_LEVEL_DOOR;
								}
								break;
							}
						}
					}
					// bot-walkability = same predicate the kernel adapter uses.
					const auto& wt = g_game().map.canWalkTo(ctx, pos);
					if (wt) {
						nt.flags |= botnav::NAV_WALKABLE;
						walkable++;
						int32_t wc = static_cast<int32_t>(AStarNodes::getTileWalkCost(ctx, wt));
						nt.walkCost = static_cast<uint8_t>(wc > 255 ? 255 : (wc < 0 ? 0 : wc));
					}
					if (nt.flags & (botnav::NAV_FLOORCHANGE | botnav::NAV_TELEPORT)) {
						fc++;
					}
				}
			}
		}
		// Town anchors (temples) that fall in the region — useful context for the sim.
		for (const auto& [townId, town] : g_game().map.towns.getTowns()) {
			auto tp = town->getTemplePosition();
			if (dump.inBounds(tp.x, tp.y, tp.z)) {
				dump.anchors.push_back({ tp.x, tp.y, tp.z, town->getName() + ":temple" });
			}
		}
		// v2: exact portal section — same classifier as the live portal graph, so
		// the offline zroute gate validates against precisely what the engine
		// will plan with (kind, direction AND landing; USE-item mechanisms like
		// sewers/ropes/shovels that v1 could not represent are included).
		collectNavPortalsInRegion(x1, y1, z1, x2, y2, z2, dump.portals);
		// Relative to the server's working directory: a hard-coded /home/tibia/canary wrote a second
		// instance's dump (the 15.25 port in /home/tibia/canary-1525, P5 #160) into the other tree.
		std::string path = fmt::format("navdump_{}_{}_{}.bin", x1, y1, z1);
		if (!dump.writeFile(path)) {
			return fmt::format("dumpnav: FAILED to write {}", path);
		}
		std::string report = fmt::format(
			"[DUMPNAV] v2 region ({},{},{})-({},{},{}) tiles={} walkable={} fc={} portals={} anchors={} → {} ({} KB)",
			x1, y1, z1, x2, y2, z2, dump.tiles.size(), walkable, fc, dump.portals.size(), dump.anchors.size(), path,
			(dump.tiles.size() * 2) / 1024);
		botlog::debug("{}", report);
		return report;
	}

	// ---- zplan: TRUE MULTI-FLOOR — plan a cross-z route from a position (or the
	// first awake bot) and print every hop. Headless verification surface for the
	// portal graph before any live walk depends on it.
	// Syntax: zplan x,y,z              (from first awake bot's position)
	//         zplan x1,y1,z1 x2,y2,z2  (explicit from → to) ----
	if (command.substr(0, 6) == "zplan ") {
		if (!zGraphReady_) {
			return "zplan: portal graph not built ([ZGRAPH] missing from startup log?)";
		}
		int fx = 0, fy = 0, fz = 0, tx = 0, ty = 0, tz = 0;
		Position from, to;
		const int n = std::sscanf(command.c_str() + 6, "%d,%d,%d %d,%d,%d", &fx, &fy, &fz, &tx, &ty, &tz);
		if (n == 6) {
			from = Position(static_cast<uint16_t>(fx), static_cast<uint16_t>(fy), static_cast<uint8_t>(fz));
			to = Position(static_cast<uint16_t>(tx), static_cast<uint16_t>(ty), static_cast<uint8_t>(tz));
		} else if (n == 3) {
			std::shared_ptr<Player> ctx;
			for (auto& b : bots_) {
				if (b.active && !b.hibernated) {
					if (auto p = b.getPlayer()) {
						from = b.currentPos;
						ctx = p;
						break;
					}
				}
			}
			if (!ctx) {
				return "zplan: no awake bot as origin (wake one or pass from + to).";
			}
			to = Position(static_cast<uint16_t>(fx), static_cast<uint16_t>(fy), static_cast<uint8_t>(fz));
		} else {
			return "zplan: syntax is 'zplan x,y,z' or 'zplan x1,y1,z1 x2,y2,z2'";
		}
		// `-v` traces every leg the planner prices ([ZLEGCOST] in the journal), which is how a
		// NO-ROUTE gets localised to the exact leg + branch that returned -1.
		const bool trace = command.find(" -v") != std::string::npos;
		std::vector<botnav::ZRouteHop> hops;
		zPlanTrace_ = trace;
		const bool planned = zPlanFullRoute(from, to, hops);
		zPlanTrace_ = false;
		if (!planned) {
			std::string bl;
			for (const auto& [key, expiry] : s_zPortalBlacklist) {
				bl += fmt::format(" ({},{},{})", static_cast<uint16_t>(key >> 24) & 0xFFFF,
					static_cast<uint16_t>(key >> 8) & 0xFFFF, static_cast<uint8_t>(key & 0xFF));
			}
			return fmt::format("[ZPLAN] ({},{},{}) -> ({},{},{}) : NO-ROUTE (portals={} blacklisted={}{}){}",
				from.x, from.y, from.z, to.x, to.y, to.z, zGraph_.size(), s_zPortalBlacklist.size(), bl,
				trace ? " [ZLEGCOST traced to journal]" : " (add -v to trace legs)");
		}
		std::string out = fmt::format("[ZPLAN] ({},{},{}) -> ({},{},{}) : {} hop(s)\n",
			from.x, from.y, from.z, to.x, to.y, to.z, hops.size());
		Position at = from;
		for (size_t i = 0; i < hops.size(); i++) {
			const auto& p = hops[i].portal;
			out += fmt::format("  hop {}: {} {} at ({},{},{}) legCheb={} lands ({},{},{})\n",
				i + 1, botnav::zPortalKindName(p.kind), p.goesDown ? "DOWN" : "UP",
				p.pos.x, p.pos.y, p.pos.z, botnav::zCheb(at, p.pos),
				p.landing.x, p.landing.y, p.landing.z);
			at = p.landing;
		}
		out += fmt::format("  final legCheb={}", botnav::zCheb(at, to));
		botlog::debug("{}", out);
		return out;
	}

	// ---- route: the COMPLETE tile-by-tile route, not just the z-hops `zplan` prints.
	// Walks the planned route leg by leg through the SAME pathfinder and the SAME 512-node
	// budget the live walker gets, so a leg that fails here is a leg the bot genuinely cannot
	// walk — no optimistic approximation, and no offline-dump divergence (this sees live doors,
	// creatures and house flags).
	//
	// On a failed leg it also prices the straight-line chunk target goTo() would have aimed at,
	// which is what separates "target is truly unreachable" from "chunking aimed into an
	// obstacle and gave up on a route that exists".
	//
	// The trailing `wide` switches the leg tracer from goTo()'s chunked 512-node walk to ONE
	// direct unchunked 4096-node / PATH_WIDE_DIST search — i.e. exactly planScopedWalk()'s
	// tier 2. Two different walkers now exist, so the diagnostic must be able to say which one it
	// is modelling; the default stays the generic walker, because reporting a route the ordinary
	// bot cannot take is the precise failure this command was built to eliminate.
	// Syntax: route x,y,z                   (from first awake bot's position)
	//         route x1,y1,z1 x2,y2,z2       (explicit from -> to)
	//         route ... wide                (model the planner's tier 2 instead) ----
	if (command.substr(0, 6) == "route ") {
		if (!zGraphReady_) {
			return "route: portal graph not built ([ZGRAPH] missing from startup log?)";
		}
		int fx = 0, fy = 0, fz = 0, tx = 0, ty = 0, tz = 0;
		Position from, to;
		std::shared_ptr<Player> mover;
		for (auto& b : bots_) {
			if (b.active && !b.hibernated) {
				if (auto p = b.getPlayer()) {
					mover = p;
					from = b.currentPos;
					break;
				}
			}
		}
		if (!mover) {
			return "route: no awake bot to use as pathfinding context (wake one first).";
		}
		const bool wideMode = command.size() >= 5 && command.compare(command.size() - 5, 5, " wide") == 0;
		const int n = std::sscanf(command.c_str() + 6, "%d,%d,%d %d,%d,%d", &fx, &fy, &fz, &tx, &ty, &tz);
		if (n == 6) {
			from = Position(static_cast<uint16_t>(fx), static_cast<uint16_t>(fy), static_cast<uint8_t>(fz));
			to = Position(static_cast<uint16_t>(tx), static_cast<uint16_t>(ty), static_cast<uint8_t>(tz));
		} else if (n == 3) {
			to = Position(static_cast<uint16_t>(fx), static_cast<uint16_t>(fy), static_cast<uint8_t>(fz));
		} else {
			return "route: syntax is 'route x,y,z' or 'route x1,y1,z1 x2,y2,z2'";
		}

		std::vector<botnav::ZRouteHop> hops;
		const bool planned = zPlanFullRoute(from, to, hops);
		std::string out = fmt::format("[ROUTE] ({},{},{}) -> ({},{},{}) : {} (mover={}, walker={})\n",
			from.x, from.y, from.z, to.x, to.y, to.z,
			planned ? fmt::format("{} hop(s)", hops.size()) : "NO Z-ROUTE (tracing direct leg only)",
			mover->getName(),
			wideMode ? "planner tier 2 (direct, 4096 nodes, dist<=200)" : "generic goTo as plain walk callers use it (direct-first at cheb 13-24, else chunked; 512 nodes, dist<=50)");

		// Build the leg list exactly as the walker experiences it: current position to the first
		// portal tile, each landing to the next portal tile, and the last landing to the target.
		struct Leg { Position a, b; std::string label; };
		std::vector<Leg> legs;
		Position at = from;
		if (planned) {
			for (size_t i = 0; i < hops.size(); i++) {
				const auto& p = hops[i].portal;
				legs.push_back({ at, p.pos, fmt::format("leg {} -> hop {} ({} {})", i + 1, i + 1,
					botnav::zPortalKindName(p.kind), p.goesDown ? "DOWN" : "UP") });
				at = p.landing;
			}
		}
		legs.push_back({ at, to, "final leg -> destination" });

		int32_t totalTiles = 0;
		int failedLegs = 0;
		for (size_t i = 0; i < legs.size(); i++) {
			const auto& L = legs[i];
			std::vector<Position> tiles;
			std::string note;
			// wide: ONE unchunked search to the true leg end, which is what the planner's tier 2
			// actually issues. Default: the chunked replay of goTo().
			const bool ok = wideMode
				? botTraceLegPath(mover, L.a, L.b, 0, tiles, /*wide=*/true)
				: botTraceLegWalk(mover, L.a, L.b, 0, tiles, note);
			if (ok) {
				totalTiles += static_cast<int32_t>(tiles.size());
				out += fmt::format("  {}: ({},{},{}) -> ({},{},{}) = {} tiles OK{}\n",
					L.label, L.a.x, L.a.y, L.a.z, L.b.x, L.b.y, L.b.z, tiles.size(),
					note.empty() ? "" : fmt::format("  [{}]", note));
				std::string tl;
				for (size_t t = 0; t < tiles.size(); t++) {
					tl += fmt::format("{}({},{},{})", t ? " " : "", tiles[t].x, tiles[t].y, tiles[t].z);
				}
				out += fmt::format("      {}\n", tl);
			} else {
				failedLegs++;
				out += fmt::format("  {}: ({},{},{}) -> ({},{},{}) = *** NO PATH *** ({})\n",
					L.label, L.a.x, L.a.y, L.a.z, L.b.x, L.b.y, L.b.z,
					note.empty() ? "no detail" : note);
				// Show how far it DID get — a leg that walks 30 tiles then stops is a different
				// bug from one that cannot take a single step.
				if (!tiles.empty()) {
					out += fmt::format("      reached {} tiles before stalling, last=({},{},{})\n",
						tiles.size(), tiles.back().x, tiles.back().y, tiles.back().z);
				}
				// Diagnose: is the target itself unreachable, or did chunking aim into a wall?
				// Only meaningful for the chunked walker — tier 2 never aims at a chunk target.
				if (wideMode) {
					out += "      (wide mode: one direct search, no chunk target to price)\n";
					continue;
				}
				const int32_t sdx = static_cast<int32_t>(L.b.x) - static_cast<int32_t>(L.a.x);
				const int32_t sdy = static_cast<int32_t>(L.b.y) - static_cast<int32_t>(L.a.y);
				const int32_t d = std::max(std::abs(sdx), std::abs(sdy));
				if (d > CHUNK_DIST) {
					const Position chunk = botnav::chunkTarget(L.a, L.b, CHUNK_DIST);
					std::vector<Position> ct;
					const bool chunkOk = botTraceLegPath(mover, L.a, chunk, 3, ct);
					out += fmt::format("      cheb={} > CHUNK_DIST={} -> goTo() would aim at ({},{},{}) which is {}\n",
						d, CHUNK_DIST, chunk.x, chunk.y, chunk.z, chunkOk ? "REACHABLE" : "ALSO UNREACHABLE");
				} else {
					out += fmt::format("      cheb={} <= CHUNK_DIST={} (no chunking; target genuinely unreachable)\n",
						d, CHUNK_DIST);
				}
			}
		}
		out += fmt::format("  TOTAL {} tiles across {} leg(s), {} failed", totalTiles, legs.size(), failedLegs);
		botlog::debug("{}", out);
		return out;
	}

	// ---- zgraph: TRUE MULTI-FLOOR — portal graph stats + portals near a position ----
	// ---- shrines: what the runtime shrine scan actually finds ----
	// FORCE-FILLS every town's memo rather than reporting only what bots happened to populate, so
	// the whole picture is one command and can be diffed against an offline OTBM scan in one go.
	// Run this BEFORE raising botShrineVisitPct: it separates "the scan is wrong" from "the walk
	// is wrong", and the stand positions it prints are valid `/cavebot <bot> goto x,y,z` arguments
	// for testing the walk on its own.
	// ---- event: seasonal event strategies (bot_event.cpp) ----
	// status | on | off | force <cake|halloween> [min] | unforce | spawn pumpkin | sites
	// Global only when addressed to "_global": the per-bot `event join|leave|status` shares the word.
	if (botName == "_global" && (command == "event" || command.rfind("event ", 0) == 0)) {
		const size_t sp = command.find(' ');
		return eventCommand(sp == std::string::npos ? "" : command.substr(sp + 1));
	}

	// ---- raid: boss raids of about 38 bots, warzones 1-3 (bot_boss.cpp) ----
	if (command == "raid" || command.rfind("raid ", 0) == 0) {
		const size_t sp = command.find(' ');
		return raidCommand(sp == std::string::npos ? "" : command.substr(sp + 1));
	}

	if (command == "shrines" || command.rfind("shrines ", 0) == 0) {
		const size_t sp = command.find(' ');
		return describeShrines(sp == std::string::npos ? "" : command.substr(sp + 1));
	}

	// ---- fishspots: what the fishing-spot index actually holds ----
	// The direct check that the water-id list matches the live map. Run this BEFORE raising
	// botFishPct: it separates "the index is wrong" from "the walk is wrong", and the stand
	// positions it prints are valid `/cavebot <bot> goto x,y,z` arguments for testing the walk
	// on its own.
	if (command == "fishspots" || command.substr(0, 10) == "fishspots ") {
		if (fishingSpots_.empty()) {
			return "fishspots: index empty — the graph build found no fishable water "
			       "(check [BotFish] at startup; a v1 zgraph cache would also do this)";
		}
		uint32_t wantTown = 0;
		if (command.size() > 10) {
			wantTown = static_cast<uint32_t>(std::atoi(command.c_str() + 10));
		}
		uint32_t total = 0;
		for (const auto& [t, v] : fishingSpots_) {
			total += static_cast<uint32_t>(v.size());
		}
		std::string out = fmt::format("[BotFish] {} spots across {} towns\n", total, fishingSpots_.size());
		for (const auto& [townId, spots] : fishingSpots_) {
			if (wantTown != 0 && townId != wantTown) {
				continue;
			}
			out += fmt::format("  town {}: {} spot(s)\n", townLabel(townId), spots.size());
			const size_t show = wantTown != 0 ? std::min<size_t>(spots.size(), 12) : std::min<size_t>(spots.size(), 2);
			for (size_t i = 0; i < show; ++i) {
				out += fmt::format("    stand ({},{},{})  water ({},{},{})\n",
					spots[i].stand.x, spots[i].stand.y, spots[i].stand.z,
					spots[i].water.x, spots[i].water.y, spots[i].water.z);
			}
		}
		botlog::debug("{}", out);
		return out;
	}


	// ---- BOT_ROUTE_SPLICE audit. READ-ONLY: it splices a COPY and reports, changing nothing.
	//
	// This exists because the offline report (tools/bot_route_splice/report.py) has no map and so
	// cannot run gates 6a/6b/6c at all — it reports every window that passes the geometric rules,
	// a strict superset. Quoting its output as a verdict is exactly how a bad Edron splice got
	// presented as real. This command is the one that actually knows.
	//
	// Syntax: splice <townId>              audit every direct route in the town
	//         splice <townId> <src> <dst>  audit ONE route through the FULL resolution, including
	//                                      the multi-hop chain fallback, so a chain splice that
	//                                      spans the join POI can be checked on demand (the
	//                                      town-wide form cannot enumerate chains — they are
	//                                      per-bot randomised).
	// ---- BOT_TRAVEL_ARRIVE_MIX audit. READ-ONLY: dumps what a landing bot could be sent to in a
	// town, and the effective weights. This is the check that a shop roll in Roshamuul has nothing
	// to resolve to BEFORE anyone wonders why the realised split is depot-heavy.
	if (command == "arrive" || command.substr(0, 7) == "arrive ") {
		int townId = -1;
		if (command.size() > 7) {
			std::sscanf(command.c_str() + 7, "%d", &townId);
		}
		auto& cm = g_configManager();
		const int32_t wD = static_cast<int32_t>(cm.getNumber(BOT_TRAVEL_ARRIVE_DEPOT_PCT));
		const int32_t wT = static_cast<int32_t>(cm.getNumber(BOT_TRAVEL_ARRIVE_TEMPLE_PCT));
		const int32_t wS = static_cast<int32_t>(cm.getNumber(BOT_TRAVEL_ARRIVE_SHOP_PCT));
		const int32_t wO = static_cast<int32_t>(cm.getNumber(BOT_TRAVEL_ARRIVE_OTHER_PCT));
		std::string out = fmt::format("[ARRIVE] weights depot={} temple={} shop={} other={} (sum={})\n",
			wD, wT, wS, wO, wD + wT + wS + wO);
		size_t withShops = 0;
		for (const auto& [tid, t] : travelArriveTargets_) {
			if (!t.shops.empty()) {
				withShops++;
			}
			if (townId >= 0 && static_cast<int>(tid) != townId) {
				continue;
			}
			out += fmt::format("  town {}  shops[{}]: {}\n", townLabel(tid), t.shops.size(),
				t.shops.empty() ? std::string("(none -- shop rolls fall back to depot)")
				                : fmt::format("{}", fmt::join(t.shops, ", ")));
			out += fmt::format("           other[{}]: {}\n", t.others.size(),
				t.others.empty() ? std::string("(none -- other rolls fall back to depot)")
				                 : fmt::format("{}", fmt::join(t.others, ", ")));
		}
		out += fmt::format("  {} of {} town(s) have any shop authored\n", withShops, travelArriveTargets_.size());
		botlog::debug("{}", out);
		return out;
	}

	if (command == "splice" || command.substr(0, 7) == "splice ") {
		int townId = 0;
		char srcBuf[64] = { 0 };
		char dstBuf[64] = { 0 };
		const int n = command.size() > 7
			? std::sscanf(command.c_str() + 7, "%d %63s %63s", &townId, srcBuf, dstBuf)
			: 0;
		if (n < 1) {
			return "splice: syntax is 'splice <townId>' or 'splice <townId> <src> <dst>'";
		}
		auto graphIt = cityRouteGraphs_.find(static_cast<uint32_t>(townId));
		if (graphIt == cityRouteGraphs_.end()) {
			return fmt::format("splice: town {} has no city routes loaded", townId);
		}

		std::vector<std::string> accepted;
		std::vector<std::string> rejected;
		size_t routesSeen = 0;
		size_t routesTouched = 0;
		size_t wpsCut = 0;

		auto auditOne = [&](const std::string& src, const std::string& dst,
		                    const std::vector<Waypoint>& wps, const std::string& chainKey) {
			routesSeen++;
			std::vector<Waypoint> copy = wps; // never touch the graph's own vector
			const size_t before = copy.size();
			std::vector<std::string> acc;
			std::vector<std::string> rej;
			const size_t cut = spliceRouteDetours(copy, chainKey.empty()
				? fmt::format("{}~{}", src, dst) : chainKey, &acc, &rej);
			if (cut > 0) {
				routesTouched++;
				wpsCut += cut;
				accepted.insert(accepted.end(), acc.begin(), acc.end());
				accepted.push_back(fmt::format("    ^ {} wps -> {}", before, copy.size()));
			}
			rejected.insert(rejected.end(), rej.begin(), rej.end());
		};

		if (n >= 3) {
			std::vector<Waypoint> scratch;
			std::string chainKey;
			const auto* route = resolveCityRoute(static_cast<uint32_t>(townId), srcBuf, dstBuf,
				scratch, chainKey);
			if (!route) {
				return fmt::format("splice: town {} has no route {} -> {} (direct or chained)",
					townId, srcBuf, dstBuf);
			}
			auditOne(srcBuf, dstBuf, *route, chainKey);
		} else {
			for (const auto& [src, dstMap] : graphIt->second.pairs) {
				for (const auto& [dst, wps] : dstMap) {
					auditOne(src, dst, wps, fmt::format("{}~{}", src, dst));
				}
			}
		}

		std::string out = fmt::format("[SPLICE] town {} — {} route(s) audited, {} would change, "
			"{} waypoint(s) cut, {} window(s) declined\n",
			townId, routesSeen, routesTouched, wpsCut, rejected.size());
		for (const auto& line : accepted) {
			out += "  ACCEPT " + line + "\n";
		}
		// Declines are the more informative half: they name which gate said no, which is how a
		// probe that is silently rejecting EVERYTHING (the inert-feature failure) is told apart
		// from one that is discriminating properly.
		for (size_t k = 0; k < rejected.size() && k < 40; k++) {
			out += "  " + rejected[k] + "\n";
		}
		if (rejected.size() > 40) {
			out += fmt::format("  ... and {} more declined window(s)\n", rejected.size() - 40);
		}
		botlog::debug("{}", out);
		return out;
	}

	// ---- #135: z-planner cost measurement ----
	// `zstat`          : cumulative reach-cache and flood figures (cheap).
	// `zstat census`   : + the sizing census (#224: a tick-sliced job, result via `zjob`).
	if (command == "zstat" || command == "zstat census") {
		if (command == "zstat census") {
			return zCensus();
		}
		return fmt::format("[ZSTAT] reachCache entries={}/{} hits={} misses={} evictions={} | floods={} avgCells={:.0f} "
			"avgUs={:.0f} | 'zstat census' for the sizing census",
			zReachCache_.size(), Z_REACH_CACHE_MAX, zReachHits_, zReachMisses_, s_zReachEvictions, s_zFloodCountTotal,
			s_zFloodCountTotal ? static_cast<double>(s_zFloodCellsTotal) / s_zFloodCountTotal : 0.0,
			s_zFloodCountTotal ? static_cast<double>(s_zFloodUsTotal) / s_zFloodCountTotal : 0.0);
	}
	// #139 D0: `zkernel [adj|ref]` shows or switches the z-planner kernel (not persisted: a restart
	// returns to adj); `zparity [N]` (default 3, max 20) diffs the two kernels' routes on N live
	// pairs (#224: a tick-sliced job, result via `zjob`).
	if (command == "zkernel" || command.substr(0, 8) == "zkernel ") {
		if (command == "zkernel adj") {
			zPlanUseAdj_ = true;
		} else if (command == "zkernel ref") {
			zPlanUseAdj_ = false;
		}
		const std::string out = fmt::format("[ZKERNEL] kernel={} adjacency entries={} adhoc={} MB={:.1f}",
			zPlanUseAdj_ ? "adj" : "ref", zAdj_.to.size(), zAdj_.adhocEntries, zAdj_.bytes() / 1048576.0);
		botlog::debug("{}", out);
		return out;
	}
	// #344: `levelgate [x,y,z]` -- the level-gate index (rooms behind level doors) and its counters; with a
	// position, the room and the level it needs.
	if (command == "levelgate" || command.substr(0, 10) == "levelgate ") {
		std::string out = fmt::format("[LEVEL_GATE] doors={} links={} rooms={} cells={} portals={} index={} build={}ms | refused: targets={} hops={} "
			"repeatHops={} portalExcl={} selSkips={} | lookaheadHeld={} levelSync={}",
			levelGate_.doors, levelGate_.links, levelGate_.gatedRooms, levelGate_.cellRoom.size(), levelGate_.portalRoom.size(),
			levelGateFromCache_ ? "cache" : "built", levelGateBuildMs_,
			s_doorGateTargetRefused, s_doorGateHopRefused, s_doorGateRepeatHops, s_doorGatePortalExcl, s_levelGateSelSkips, s_lookaheadHeld,
			s_levelSyncChanges);
		int px = 0, py = 0, pz = 0;
		if (command.size() > 10 && std::sscanf(command.c_str() + 10, "%d,%d,%d", &px, &py, &pz) == 3) {
			const Position p(static_cast<uint16_t>(px), static_cast<uint16_t>(py), static_cast<uint8_t>(pz));
			const uint32_t room = levelGateRoomOf(p);
			const auto& door = levelGate_.roomDoor[room < levelGate_.roomDoor.size() ? room : 0];
			out += fmt::format(" | ({},{},{}): room={} gate={} door=({},{},{})", px, py, pz, room, levelGate_.reqOf(room), door.x, door.y, door.z);
		}
		botlog::debug("{}", out);
		return out;
	}
	// #389: `townpick` status, `townpick on|off` (A/B: off = straight-line town picks), `townpick x,y,z` (the
	// pick at a tile, planning far temples without a deadline, with the table's towns and cached estimates).
	if (command == "townpick" || command.substr(0, 9) == "townpick ") {
		return townPickCommand(command.size() > 9 ? command.substr(9) : std::string());
	}
	// #138 C': `zoracle on|off` switches the negative-only oracle (not persisted); `zoracle [N]` checks
	// it against the planner on N sampled pairs (#224: a tick-sliced job, result via `zjob`).
	if (command == "zoracle" || command.substr(0, 8) == "zoracle ") {
		if (command == "zoracle on" || command == "zoracle off") {
			zOracleOff_ = command == "zoracle off";
			return fmt::format("[ZORACLE] {} (unreachable answers so far: {})", zOracleOff_ ? "off" : "on", s_zOracleUnreach);
		}
		int n = 200;
		if (command.size() > 8) {
			n = std::atoi(command.c_str() + 8);
		}
		return zOracleCheck(static_cast<uint32_t>(std::clamp(n, 1, 2000)));
	}
	// #137 B: `zpass` shows the passability bitmap; `zpass parity [z]` diffs it against the live
	// predicate over every present cell (#224: a tick-sliced job, result via `zjob`).
	if (command == "zpass" || command.substr(0, 6) == "zpass ") {
		if (command.substr(0, 12) == "zpass parity") {
			int z = -1;
			if (command.size() > 12) {
				z = std::atoi(command.c_str() + 12);
			}
			return zPassParity(z);
		}
		return fmt::format("[ZPASS] built={} blocks={} passableCells={} MB={:.1f} | 'zpass parity [z]' diffs it against the live map",
			zPass_.built(), zPass_.blockCount(), zPass_.passableCells(), zPass_.bytes() / 1048576.0);
	}
	if (command == "zparity" || command.substr(0, 8) == "zparity ") {
		int n = 3;
		if (command.size() > 8) {
			n = std::atoi(command.c_str() + 8);
		}
		return zParity(static_cast<uint32_t>(std::clamp(n, 1, 20)));
	}
	// #224: `zjob` shows the running admin nav job (or the last result); `zjob cancel` stops it.
	if (command == "zjob" || command.substr(0, 5) == "zjob ") {
		return zJobCommand(command.size() > 5 ? command.substr(5) : std::string());
	}
	// `zbench x1,y1,z1 x2,y2,z2 [N] [cold]`: replay one pair as an admin plan (no negative-cache answer)
	// N times (default 3, max 20) and report each run's cost split. `cold` drops the shared reach cache
	// before the first run, so run 1 = a cold plan and runs 2..N = warm. #224: a tick-sliced job (each
	// run's figures are summed over its slices), result via `zjob`.
	if (command.substr(0, 7) == "zbench ") {
		int fx = 0, fy = 0, fz = 0, tx = 0, ty = 0, tz = 0, n = 3;
		const int got = std::sscanf(command.c_str() + 7, "%d,%d,%d %d,%d,%d %d", &fx, &fy, &fz, &tx, &ty, &tz, &n);
		if (got < 6) {
			return "zbench: syntax is 'zbench x1,y1,z1 x2,y2,z2 [N] [cold]'";
		}
		n = std::clamp(got >= 7 ? n : 3, 1, 20);
		const Position from(static_cast<uint16_t>(fx), static_cast<uint16_t>(fy), static_cast<uint8_t>(fz));
		const Position to(static_cast<uint16_t>(tx), static_cast<uint16_t>(ty), static_cast<uint8_t>(tz));
		return zBenchStart(from, to, n, command.find(" cold") != std::string::npos);
	}

	if (command == "zgraph" || command.substr(0, 7) == "zgraph ") {
		if (!zGraphReady_) {
			return "zgraph: portal graph not built";
		}
		const uint64_t reachTotal = zReachHits_ + zReachMisses_;
		std::string out = fmt::format(
			"[ZGRAPH] portals={} blacklisted={} componentAnchors={}\n"
			"[ZREACH] cache entries={}/{} hits={} misses={} hit%={}\n",
			zGraph_.size(), s_zPortalBlacklist.size(), zPortalComponent_.size(),
			zReachCache_.size(), Z_REACH_CACHE_MAX, zReachHits_, zReachMisses_,
			reachTotal ? (zReachHits_ * 100 / reachTotal) : 0);
		int px = 0, py = 0, pz = 0;
		if (std::sscanf(command.c_str() + 6, " %d,%d,%d", &px, &py, &pz) == 3) {
			const Position c(static_cast<uint16_t>(px), static_cast<uint16_t>(py), static_cast<uint8_t>(pz));
			int shown = 0;
			zGraph_.forEachOnFloorNear(c.z, c, 30, [&](uint32_t, const botnav::ZPortal& p) {
				if (shown++ < 20) {
					out += fmt::format("  {} {} ({},{},{}) -> ({},{},{})\n",
						botnav::zPortalKindName(p.kind), p.goesDown ? "DOWN" : "UP",
						p.pos.x, p.pos.y, p.pos.z, p.landing.x, p.landing.y, p.landing.z);
				}
			});
			out += fmt::format("  ({} portals within 30 tiles of ({},{},{}))", shown, c.x, c.y, c.z);
		}
		return out;
	}

	// ---- npcapproach: BOT_NAV_REALISM Phase 8 — inspect the approach tiles derived for an NPC.
	// Headless test surface for increment 1 (and the resolver in increment 2) so the anchor data
	// can be verified from the bot_commands queue before any live caller depends on it. ----
	if (command.substr(0, 12) == "npcapproach ") {
		const std::string npcName = command.substr(12);
		auto it = npcAnchors_.find(npcName);
		if (it == npcAnchors_.end()) {
			return fmt::format("npcapproach: no anchors for '{}' (total anchored NPC names: {})",
				npcName, npcAnchors_.size());
		}
		std::string out = fmt::format("[NPC_APPROACH] '{}' — {} instance(s)\n", npcName, it->second.size());
		for (const auto& a : it->second) {
			out += fmt::format("  npc=({},{},{}) town={} tiles={}:",
				a.npcPos.x, a.npcPos.y, a.npcPos.z, townLabel(a.townId), a.approachTiles.size());
			for (const auto& t : a.approachTiles) {
				out += fmt::format(" ({},{},{})", t.x, t.y, t.z);
			}
			out += "\n";
		}
		// Exercise the resolver end-to-end with a real bot so reservations are observable before
		// any production caller depends on it: resolve twice and confirm the second bot is handed
		// a DIFFERENT tile (i.e. the first bot's claim was honoured).
		BotState* b1 = nullptr;
		BotState* b2 = nullptr;
		for (auto& b : bots_) {
			if (!b.active) continue;
			if (!b1) { b1 = &b; continue; }
			b2 = &b;
			break;
		}
		if (b1) {
			Position t1;
			bool fb1 = false;
			if (resolveNpcApproach(*b1, npcName, t1, fb1)) {
				out += fmt::format("  resolve#1 guid={} -> ({},{},{}) fallback={}\n",
					b1->guid, t1.x, t1.y, t1.z, fb1 ? 1 : 0);
			}
			if (b2) {
				Position t2;
				bool fb2 = false;
				if (resolveNpcApproach(*b2, npcName, t2, fb2)) {
					out += fmt::format("  resolve#2 guid={} -> ({},{},{}) fallback={} distinctFrom#1={}\n",
						b2->guid, t2.x, t2.y, t2.z, fb2 ? 1 : 0,
						(t1.x != t2.x || t1.y != t2.y || t1.z != t2.z) ? "YES" : "NO");
				}
				releaseNpcApproach(b2->guid);
			}
			releaseNpcApproach(b1->guid); // don't leave test claims behind
		}
		out += fmt::format("  activeReservations={} overflowEvents={}\n",
			s_approachReservations.size(), s_approachOverflow);
		botlog::debug("{}", out);
		return out;
	}

	// ---- cache: BOT_NAV_REALISM Phase 5 — per-name cache hit rate + recompute cost ----
	if (command == "cache") {
		std::string out = "[CACHE] name | hits | misses | hit% | avgUs | worstUs\n";
		for (size_t i = 0; i < static_cast<size_t>(BotCacheId::COUNT); i++) {
			const auto& st = botCacheStats_[i];
			const uint64_t total = st.hits + st.misses;
			out += fmt::format("  {} | {} | {} | {}% | {} | {}\n",
				kBotCacheNames[i], st.hits, st.misses,
				total ? (st.hits * 100 / total) : 0,
				st.misses ? (st.totalUs / st.misses) : 0,
				st.worstUs);
		}
		botlog::debug("{}", out);
		return out;
	}

	// ---- PERF STRESS HARNESS: window telemetry ----
	//
	// Output is single-line JSON so tools/botperf/collect.py can parse it straight out of the
	// bot_commands.result column. Split across three commands on purpose: one blob carrying
	// histograms + phases + config would exceed even the raised 32000-byte result cap, and the
	// truncation is silent (it clips mid-string and the JSON then parses as garbage). Config is
	// NOT duplicated here -- the harness calls the existing `_global botcfg` for that.
	if (command == "perfreset") {
		botPerf_.reset();
		botPerf_.windowStartMs = OTSYS_TIME();
		return "{\"ok\":true,\"cmd\":\"perfreset\"}";
	}

	if (command == "perfstat") {
		const auto& p = botPerf_;
		const int64_t windowMs = p.windowStartMs ? (OTSYS_TIME() - p.windowStartMs) : 0;
		auto hist = [](const char* name, const BotPerfHist& h) {
			std::string b;
			for (size_t i = 0; i < kPerfBucketCount; i++) {
				if (i) { b += ","; }
				b += std::to_string(h.buckets[i]);
			}
			return fmt::format(
				"\"{}\":{{\"n\":{},\"mean\":{:.3f},\"p50\":{},\"p95\":{},\"p99\":{},"
				"\"max\":{:.3f},\"buckets\":[{}]}}",
				name, h.count, h.meanMs(), h.pctileMs(0.50), h.pctileMs(0.95), h.pctileMs(0.99),
				static_cast<double>(h.worstUs) / 1000.0, b);
		};
		std::string out = "{";
		out += fmt::format("\"cmd\":\"perfstat\",\"window_ms\":{},\"ticks\":{},", windowMs, p.ticks);
		out += hist("body_wall", p.bodyWall) + ",";
		out += hist("body_cpu", p.bodyCpu) + ",";
		out += hist("gap_wall", p.gapWall) + ",";
		out += hist("virtual_tick", p.virtualTickWall) + ",";
		out += hist("flush_nav", p.flushNavWall) + ",";
		out += fmt::format(
			"\"counters\":{{\"wakes_teleport\":{},\"budget_served\":{},\"budget_deferred\":{},"
			"\"budget_observed_exempt\":{},\"tick_slow\":{},\"gap_slow\":{}}},",
			p.wakesTeleport, p.budgetServed, p.budgetDeferred, p.budgetObservedExempt,
			p.tickSlowCrossings, p.gapSlowCrossings);
		out += fmt::format(
			"\"gauges\":{{\"awake\":{},\"hibernated\":{},\"anchors\":{},\"probes\":{},"
			"\"real_players\":{}}},",
			p.gaugeAwake, p.gaugeHibernated, p.gaugeAnchors, p.gaugeProbes, p.gaugeRealPlayers);
		// bucket_bounds ship with the payload so the analysis side never has to hardcode them
		// and silently drift from the engine.
		out += "\"bucket_bounds_ms\":[";
		for (size_t i = 0; i < std::size(kPerfBucketBoundsMs); i++) {
			if (i) { out += ","; }
			out += std::to_string(kPerfBucketBoundsMs[i]);
		}
		out += "]}";
		botlog::debug("[PERFSTAT] {}", out);
		return out;
	}

	if (command == "perfphases") {
		const auto& p = botPerf_;
		std::string out = fmt::format("{{\"cmd\":\"perfphases\",\"ticks\":{},\"phases\":[", p.ticks);
		for (size_t i = 0; i < static_cast<size_t>(BotTickPhase::COUNT); i++) {
			const auto& h = p.phase[i];
			if (i) { out += ","; }
			out += fmt::format(
				"{{\"name\":\"{}\",\"n\":{},\"mean\":{:.3f},\"p95\":{},\"p99\":{},"
				"\"max\":{:.3f},\"total_ms\":{:.1f}}}",
				kBotTickPhaseNames[i], h.count, h.meanMs(), h.pctileMs(0.95), h.pctileMs(0.99),
				static_cast<double>(h.worstUs) / 1000.0,
				static_cast<double>(h.sumUs) / 1000.0);
		}
		out += "],\"worst_ticks\":[";
		bool first = true;
		for (size_t i = 0; i < kPerfWorstTicks; i++) {
			const auto& w = p.worst[i];
			if (w.bodyWallMs <= 0) { continue; }
			if (!first) { out += ","; }
			first = false;
			// body_cpu against body_wall is the diagnosis: near-equal means the tick was
			// computing, far-below means it was blocked or preempted.
			out += fmt::format(
				"{{\"body_wall\":{},\"body_cpu\":{},\"phase\":\"{}\",\"phase_ms\":{},\"awake\":{}}}",
				w.bodyWallMs, w.bodyCpuMs,
				w.phase < static_cast<uint8_t>(BotTickPhase::COUNT)
					? kBotTickPhaseNames[w.phase] : "?",
				w.phaseMs, w.awake);
		}
		out += "]}";
		botlog::debug("[PERFPHASES] {}", out);
		return out;
	}

	// ---- PERF STRESS HARNESS: probe bots ----
	//
	// A probe is an ordinary bot flagged as if a human were cast-watching it. That one flag makes
	// every observer gate treat it as a camera, so it wakes neighbours and arms observed-tier
	// behaviour exactly as a real player standing there would -- which is the whole point: it
	// reproduces the manual "log in and walk around" ritual with no client.
	if (command == "probe list") {
		if (s_probeBots.empty()) { return "[PROBE] none"; }
		std::string out = fmt::format("[PROBE] {} active\n", s_probeBots.size());
		for (uint32_t guid : s_probeBots) {
			auto it = guidToIndex_.find(guid);
			if (it == guidToIndex_.end()) { continue; }
			const auto& b = bots_[it->second];
			out += fmt::format("  {} guid={} pos=({},{},{}) hib={} pinned={}\n",
				b.name, guid, b.currentPos.x, b.currentPos.y, b.currentPos.z,
				b.hibernated ? "yes" : "no",
				s_debugPinned.count(guid) ? "yes" : "no");
		}
		return out;
	}

	if (command == "probe clear") {
		const size_t n = clearAllProbeBots();
		return fmt::format("[PROBE] cleared {} probe(s)", n);
	}

	// Mass hibernate: the harness needs a deterministic floor before every window, and only a
	// per-bot `hibernate` existed. Paced by the same Lua monitor, so this is a request, not an
	// instant state change -- the harness polls until the count settles.
	if (command == "hibernateall") {
		const uint32_t n = hibernateAllEligibleBots();
		return fmt::format("[PROBE] hibernated {} bot(s), skipped {} visible, {} pinned (pinned bots only sleep "
			"by name: `/cavebot <bot> hibernate`)", n, s_hibAllSkippedVisible, s_hibAllSkippedPinned);
	}

	// ---- tpscan: read-only tile inspector for teleport / floor-change tiles ----
	// BOT_TELEPORT_TILE_SAFETY Phase 0. Answers three diagnostic questions that cannot be
	// settled from source: (D2) does a walk-on teleporter actually exist near a given spot
	// and WHERE does it send you (destPos, not just presence — a fixed destination means
	// every bot using it lands in the same town); (D3) do the adventurer's-stone forcefields
	// carry TILESTATE_TELEPORT; (D1) what item really sits on a reported trapdoor tile, and
	// would the unsafe-wake mask reject it.
	//
	// Prints the CENTER tile in full regardless, plus every tile in radius that carries a
	// floor-change or teleport flag. Anything else is omitted so the output stays readable.
	// Pure read-only: no tile, item or bot state is modified.
	if (command.substr(0, 7) == "tpscan ") {
		int px = 0, py = 0, pz = 0, radius = 8;
		const int parsed = std::sscanf(command.c_str() + 6, " %d,%d,%d %d", &px, &py, &pz, &radius);
		if (parsed < 3) {
			return "usage: tpscan <x>,<y>,<z> [radius=8]";
		}
		radius = std::max(0, std::min(radius, 15)); // bound the output
		const Position center(static_cast<uint16_t>(px), static_cast<uint16_t>(py), static_cast<uint8_t>(pz));

		// Same mask chooseWakePosition/chooseSafePartyFollowPos reject on (isUnsafeWakeTile,
		// bot_waypoint.cpp). Reported per tile so D1 is answerable directly from the output
		// rather than by eyeballing item ids against items.xml.
		constexpr uint32_t kUnsafeWakeMask =
			TILESTATE_BLOCKSOLID | TILESTATE_BLOCKPATH |
			TILESTATE_IMMOVABLEBLOCKSOLID | TILESTATE_IMMOVABLEBLOCKPATH |
			TILESTATE_FLOORCHANGE | TILESTATE_TELEPORT |
			TILESTATE_DEPOT | TILESTATE_MAGICFIELD;

		auto describeTile = [&](const Position& p, bool isCenter) -> std::string {
			auto tile = g_game().map.getTile(p);
			if (!tile) {
				return isCenter ? fmt::format("  ({},{},{}) NO TILE (void)\n", p.x, p.y, p.z) : std::string();
			}
			const bool fc = tile->hasFlag(TILESTATE_FLOORCHANGE);
			const bool tp = tile->hasFlag(TILESTATE_TELEPORT);
			if (!isCenter && !fc && !tp) {
				return std::string();
			}

			std::string flags;
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_DOWN)) flags += "FC_DOWN ";
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_NORTH)) flags += "FC_N ";
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_SOUTH)) flags += "FC_S ";
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_EAST)) flags += "FC_E ";
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_WEST)) flags += "FC_W ";
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_SOUTH_ALT)) flags += "FC_S_ALT ";
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_EAST_ALT)) flags += "FC_E_ALT ";
			if (tp) flags += "TELEPORT ";
			if (tile->hasFlag(TILESTATE_PROTECTIONZONE)) flags += "PZ ";
			if (tile->hasFlag(TILESTATE_BLOCKSOLID)) flags += "BLOCKSOLID ";
			if (tile->hasFlag(TILESTATE_BLOCKPATH)) flags += "BLOCKPATH ";
			if (tile->hasFlag(TILESTATE_DEPOT)) flags += "DEPOT ";
			if (tile->hasFlag(TILESTATE_MAGICFIELD)) flags += "MAGICFIELD ";
			if (flags.empty()) flags = "-";

			std::string out = fmt::format("  ({},{},{}){} flags=[{}]\n",
				p.x, p.y, p.z, isCenter ? " <-- CENTER" : "", flags);

			// Destination is the whole point for D2 — presence alone doesn't tell us whether
			// the flame actually goes anywhere (an unset ATTR_TELE_DEST silently no-ops in
			// Teleport::addThing).
			if (const auto& teleport = tile->getTeleportItem()) {
				const Position& dest = teleport->getDestPos();
				const bool valid = (dest.x != 0 || dest.y != 0 || dest.z != 0);
				out += fmt::format("      teleport dest=({},{},{}) {}\n",
					dest.x, dest.y, dest.z,
					valid ? "VALID" : "*** UNSET (0,0,0) — Teleport::addThing silently no-ops ***");
			}

			if (const auto& ground = tile->getGround()) {
				const int32_t aid = static_cast<int32_t>(ground->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID));
				out += fmt::format("      ground id={} '{}'{}\n",
					ground->getID(), ground->getName(),
					aid > 0 ? fmt::format(" aid={}{}", aid, g_moveEvents().hasActionId(aid) ? " [MOVEEVENT]" : "") : "");
			}
			if (const auto* items = tile->getItemList()) {
				for (const auto& item : *items) {
					const int32_t aid = static_cast<int32_t>(item->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID));
					out += fmt::format("      item   id={} '{}'{}\n",
						item->getID(), item->getName(),
						aid > 0 ? fmt::format(" aid={}{}", aid, g_moveEvents().hasActionId(aid) ? " [MOVEEVENT]" : "") : "");
				}
			}
			if (g_moveEvents().hasPosition(p)) {
				out += "      [MOVEEVENT registered on this exact position]\n";
			}
			out += fmt::format("      unsafeWakeMask={} (a bot must never be TELEPORTED onto this tile if YES)\n",
				tile->hasFlag(kUnsafeWakeMask) ? "YES" : "no");
			return out;
		};

		std::string out = fmt::format("[TPSCAN] center=({},{},{}) radius={}\n", center.x, center.y, center.z, radius);
		out += describeTile(center, /*isCenter=*/true);
		uint32_t hits = 0;
		for (int dy = -radius; dy <= radius; ++dy) {
			for (int dx = -radius; dx <= radius; ++dx) {
				if (dx == 0 && dy == 0) continue; // already printed as CENTER
				const Position p(static_cast<uint16_t>(px + dx), static_cast<uint16_t>(py + dy),
					static_cast<uint8_t>(pz));
				std::string desc = describeTile(p, /*isCenter=*/false);
				if (!desc.empty()) {
					out += desc;
					hits++;
				}
			}
		}
		out += fmt::format("[TPSCAN] {} floor-change/teleport tile(s) within radius {}\n", hits, radius);
		botlog::debug("{}", out);
		return out;
	}

	// ---- botcfg: dump every BOT_NAV_REALISM tunable as actually loaded ----
	// Generated from the same X-macro table as the enumerators and the load calls, so this
	// listing cannot drift from what the server really registered. This is the check that a
	// key is wired end to end: an enumerator paired with the wrong Lua key, or a config.lua
	// entry that never reaches the engine, both show up here as a wrong/default value.
	// Why is a position considered in-town (and therefore NOT roam-suppressed)? The verdict is
	// three rules deep and the failure mode is silent — roam simply keeps running and nothing says
	// which rule decided that. Answers it directly rather than by inference.
	if (command.rfind("intown ", 0) == 0) {
		int x = 0, y = 0, z = 0;
		if (std::sscanf(command.c_str() + 7, "%d,%d,%d", &x, &y, &z) != 3) {
			return "usage: /cavebot _global intown <x>,<y>,<z>";
		}
		const Position p(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
		auto tile = g_game().map.getTile(p);
		const bool pz = tile && tile->hasFlag(TILESTATE_PROTECTIONZONE);

		std::string townLine = "  rule2 temple: no town within radius\n";
		const auto& walkZ = getCityWalkZ();
		for (const auto& [id, town] : g_game().map.towns.getTowns()) {
			if (id == 0 || !town) continue;
			const auto tp = town->getTemplePosition();
			const int32_t d = std::max(std::abs(x - static_cast<int32_t>(tp.x)),
			                           std::abs(y - static_cast<int32_t>(tp.y)));
			if (d > ROAM_TOWN_RADIUS) continue;
			auto wit = walkZ.find(id);
			const int32_t cityZ = (wit != walkZ.end()) ? static_cast<int32_t>(wit->second)
			                                          : static_cast<int32_t>(tp.z);
			townLine = fmt::format("  rule2 temple: town {} '{}' temple=({},{},{}) dist={} cityZ={} dz={} -> {}\n",
				id, town->getName(), tp.x, tp.y, tp.z, d, cityZ, z - cityZ,
				(z - cityZ == 0 || z - cityZ == -1) ? "IN TOWN" : ((z - cityZ == 1 && pz) ? "IN TOWN (pz)" : "no"));
			break;
		}

		int32_t npcCount = 0;
		std::string npcNames;
		for (const auto& [name, instances] : npcAnchors_) {
			for (const auto& a : instances) {
				if (a.npcPos.z != p.z) continue;
				const int32_t d = std::max(std::abs(x - static_cast<int32_t>(a.npcPos.x)),
				                           std::abs(y - static_cast<int32_t>(a.npcPos.y)));
				if (d <= ROAM_TOWN_NPC_RADIUS) {
					if (npcCount < 4) npcNames += fmt::format("{}@{} ", name, d);
					npcCount++;
				}
			}
		}
		return fmt::format("[INTOWN] ({},{},{}) verdict={}\n  rule1 pz: {}\n{}  rule3 npcs: {} within {} on z{} (need 2) {}\n"
			"  huntRepelPts={} playerHuntFlags={}",
			x, y, z, isInTownArea(p) ? "IN TOWN (roam allowed)" : "OUT OF TOWN (roam suppressed if flagged)",
			pz ? "yes -> IN TOWN" : "no",
			townLine, npcCount, ROAM_TOWN_NPC_RADIUS, z, npcNames,
			huntRepelPts_.size(), playerHuntEngaged_.size());
	}

	// ---- BOT_AMBIENT_ROAM observability ----
	// #32 placement guards: `placeguard [status | dawnport | at x,y,z [level] | rebuild]`.
	if (command == "placeguard" || command.rfind("placeguard ", 0) == 0) {
		return placeGuardCommand(command.substr(std::string_view("placeguard").size()));
	}
	if (command == "roam") {
		std::string out = buildRoamReport();
		botlog::debug("{}", out);
		return out;
	}

	// A synthetic anchor, so the feature is drivable with nobody logged in. This is a deliverable
	// rather than a convenience: an anchor is a real player or a cast-watched bot, neither of
	// which exists in a headless run, so without it not one line of roam can be exercised from
	// the bot_commands queue.
	if (command == "roamanchor off") {
		roamDebugAnchor_ = Position();
		return "[ROAM] debug anchor cleared";
	}
	if (command.rfind("roamanchor ", 0) == 0) {
		int x = 0, y = 0, z = 0;
		if (std::sscanf(command.c_str() + 11, "%d,%d,%d", &x, &y, &z) != 3
			|| x <= 0 || y <= 0 || z < 0 || z > 15) {
			return "usage: /cavebot _global roamanchor <x>,<y>,<z> | roamanchor off";
		}
		roamDebugAnchor_ = Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
		return fmt::format("[ROAM] debug anchor set to ({},{},{})", x, y, z);
	}

	// BOT_CORPSE_LOOT counters. Read-only; the acceptance signal is openedAdj+openedWalk
	// against the kill count, plus guardSuppressed staying non-zero whenever real players
	// are actually around (it proves the public-cleanup guard is live, not merely coded).
	if (command == "lootstats") {
		const uint64_t opened = s_lootStats.openedAdj + s_lootStats.openedWalk + s_lootStats.openedPublic;
		size_t liveRuns = 0, claimedNow = 0, blockedNow = 0;
		for (const auto& [guid, run] : s_lootRun) {
			if (run.hasTarget) liveRuns++;
			claimedNow += run.claimed.size();
			blockedNow += run.blocked.size();
		}
		return fmt::format(
			"[LOOT] enable={} walk={} publicCleanup={} radius={} windowMs={} scanMs={}\n"
			"[LOOT] opened={} (adj={} walk={} public={})\n"
			"[LOOT] census={} claimed={} walkArrived={} walkFail={} blacklisted={}\n"
			"[LOOT] guardSuppressed={} runsStarted={} walkDropped={}\n"
			"[LOOT] adjArmed={} adjCancelled={} sweeps={} mostAtOnce={}\n"
			"[LOOT] live: runs={} states={} claimed={} blocked={}",
			lootCfg_.enable ? "true" : "false", lootCfg_.walk ? "true" : "false",
			lootCfg_.publicCleanup ? "true" : "false", lootCfg_.radius,
			lootCfg_.windowMs, lootCfg_.scanMs,
			opened, s_lootStats.openedAdj, s_lootStats.openedWalk, s_lootStats.openedPublic,
			s_lootStats.censusPasses, s_lootStats.claimed, s_lootStats.walkArrived,
			s_lootStats.walkFail, s_lootStats.blacklisted,
			s_lootStats.guardSuppressed, s_lootStats.runsStarted, s_lootStats.walkDropped,
			s_lootStats.adjArmed, s_lootStats.adjCancelled, s_lootStats.adjSweeps, s_lootStats.adjSweepMax,
			liveRuns, s_lootRun.size(), claimedNow, blockedNow);
	}

	// ---- activity: the BOT_ACTIVITY_PCT tables, as configured and as realised ----
	// Answers the question the config file cannot: a percentage is what a bot ATTEMPTS,
	// and HUNT/PARTY are finite pools whose attempts routinely fail, so nominal and
	// realised legitimately differ. Showing both is what keeps the numbers honest.
	if (command == "activity") {
		return activityReport();
	}

	// ---- loglevel [level]: what the bots print, until the next config reload (playerbotsLogLevel) ----
	if (command.starts_with("loglevel")) {
		const std::string level = command.size() > 9 ? command.substr(9) : std::string();
		if (!level.empty() && !botlog::setLevel(level)) {
			return "loglevel: use trace, debug, info, warning, error or off";
		}
		return "loglevel=" + botlog::getLevel();
	}

	if (command == "botcfg") {
		std::string out = "[BOT_CFG] BOT_NAV_REALISM keys (src/config/bot_config_keys.hpp)\n";
#define BOT_CFG_DUMP_INT(enumKey, luaKey, defaultValue) \
	out += fmt::format("  {:<34} = {}\n", luaKey, g_configManager().getNumber(enumKey));
#define BOT_CFG_DUMP_BOOL(enumKey, luaKey, defaultValue) \
	out += fmt::format("  {:<34} = {}\n", luaKey, g_configManager().getBoolean(enumKey) ? "true" : "false");
#define BOT_CFG_DUMP_STR(enumKey, luaKey, defaultValue) \
	out += fmt::format("  {:<34} = \"{}\"\n", luaKey, g_configManager().getString(enumKey));
		BOT_NAV_REALISM_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		out += "[BOT_CFG] BOT_SUPPLY_REALISM keys (src/config/bot_config_keys.hpp)\n";
		BOT_ACTIVITY_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		out += "[BOT_CFG] BOT_MARKET_ACCEPT keys (src/config/bot_config_keys.hpp)\n";
		BOT_MARKET_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		out += "[BOT_CFG] BOT_PARTY_TRAIL keys (src/config/bot_config_keys.hpp)\n";
		BOT_PARTY_TRAIL_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		out += "[BOT_CFG] BOT_AMBIENT_ROAM keys (src/config/bot_config_keys.hpp)\n";
		BOT_AMBIENT_ROAM_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		out += "[BOT_CFG] BOT_LURE_KITE keys (src/config/bot_config_keys.hpp)\n";
		BOT_LURE_KITE_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		out += "[BOT_CFG] BOT_CORPSE_LOOT keys (src/config/bot_config_keys.hpp)\n";
		BOT_CORPSE_LOOT_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		out += fmt::format("[BOT_CFG] BOT_ACTIVITY_PCT keys{}\n", activityTableStatusSuffix());
		BOT_ACTIVITY_PCT_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// NOTE: this dump is a THIRD site the X-macro does not generate. The table produces the
		// ConfigKey_t enumerator and the configmanager load call automatically, but every table
		// has to be listed here by hand — so a new table loads correctly and is simply INVISIBLE
		// to `/cavebot botcfg` until it is added. That was missed once for BOT_SHRINE and the
		// symptom was exactly the failure this command exists to rule out: keys that are live in
		// the engine but unverifiable from the outside. Two of the keys below are TABLE B rows,
		// so they print here rather than with the other nine.
		out += "[BOT_CFG] BOT_SHRINE keys (src/config/bot_config_keys.hpp)\n";
		BOT_SHRINE_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// BOT_TEST_HARNESS Phase 2. Listed here in the SAME commit as the table (see the NOTE above).
		// These are the config.lua DEFAULTS; the live runtime values are in `/cavebot audit status`.
		out += "[BOT_CFG] BOT_AUDIT keys (src/config/bot_config_keys.hpp; runtime: /cavebot audit status)\n";
		BOT_AUDIT_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// #123. Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] BOT_PVP_SANITY keys (src/config/bot_config_keys.hpp)\n";
		BOT_PVP_SANITY_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// #153. Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] BOT_CAMERA keys (src/config/bot_config_keys.hpp)\n";
		BOT_CAMERA_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		out += "[BOT_CFG] BOT_SPAR keys (src/config/bot_config_keys.hpp)\n";
		BOT_SPAR_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// #102 realism (batch 7). Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] BOT_REALISM keys (src/config/bot_config_keys.hpp)\n";
		BOT_REALISM_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// Batch 7 (#30, #96). Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] BOT_LEARNING keys (src/config/bot_config_keys.hpp)\n";
		BOT_LEARNING_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// #198. Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] BOT_MOVEMENT keys (src/config/bot_config_keys.hpp)\n";
		BOT_MOVEMENT_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// #80. Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] BOT_GUILD_ASSIST keys (src/config/bot_config_keys.hpp; runtime switch: /cavebot guilds assist)\n";
		BOT_GUILD_ASSIST_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// #81. Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] BOT_GUILD_PLAYERS keys (src/config/bot_config_keys.hpp; runtime switch: /cavebot guilds players)\n";
		BOT_GUILD_PLAYERS_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// #450. Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] BOT_TRADE_DELIVERY keys (src/config/bot_config_keys.hpp)\n";
		BOT_TRADE_DELIVERY_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// #482. Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] BOT_BOOT_WARM keys (src/config/bot_config_keys.hpp)\n";
		BOT_BOOT_WARM_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// #416. Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] BOT_CHAT_CORPUS keys (src/config/bot_config_keys.hpp)\n";
		BOT_CHAT_CORPUS_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// Seasonal event strategies. Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] BOT_EVENT keys (src/config/bot_config_keys.hpp; runtime: /cavebot event status)\n";
		BOT_EVENT_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// #5/#71. Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] WORLD_AREA keys (src/config/bot_config_keys.hpp; area music + ambient city rule)\n";
		WORLD_AREA_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
		// Listed here in the SAME commit as the table (see the NOTE above).
		out += "[BOT_CFG] BOT_POPULATION keys (src/config/bot_config_keys.hpp; pool: [BOT_POOL] at boot, curve: /cavebot schedule status)\n";
		BOT_POPULATION_CONFIG_KEYS(BOT_CFG_DUMP_INT, BOT_CFG_DUMP_BOOL, BOT_CFG_DUMP_STR)
#undef BOT_CFG_DUMP_INT
#undef BOT_CFG_DUMP_BOOL
#undef BOT_CFG_DUMP_STR
		botlog::debug("{}", out);
		return out;
	}

	// ---- BOT_PARTY_INVITE_RENDEZVOUS debug/observability ----

	// reloadconfig: re-read config.lua at runtime (stock canary's own /reload config, which needs
	// a god character). Exposed here so the bot_commands queue can retune a switch headlessly
	// instead of forcing a full restart that would evict every logged-in player and bot.
	if (command == "reloadconfig") {
		const bool ok = g_configManager().reload();
		// The engine reads its tunables from 5s-refreshed caches, so force one now rather than
		// leaving the caller to guess whether the new values are live yet.
		refreshLivenessCfgIfStale(0); // 0 = ignore the 5s cadence, refresh right now
		return fmt::format("Config reload {}. botPartyInviteEnable={} botPartyRvEnable={} "
			"botPartyFollowDist={}",
			ok ? "OK" : "FAILED",
			g_configManager().getBoolean(BOT_PARTY_INVITE_ENABLE) ? "true" : "false",
			g_configManager().getBoolean(BOT_PARTY_RV_ENABLE) ? "true" : "false",
			g_configManager().getNumber(BOT_PARTY_FOLLOW_DIST));
	}

	// invites: dump the acceptance machine + every online leader's pending bot invitees.
	if (command == "invites") {
		std::string out = fmt::format("[PINVITE] pending={} (enable={} pollMs={})\n",
			s_pendingInvites.size(), inviteCfg_.enable ? "true" : "false", inviteCfg_.pollMs);
		const int64_t nowMs = OTSYS_TIME();
		for (const auto& [botGuid, pi] : s_pendingInvites) {
			auto it = guidToIndex_.find(botGuid);
			auto inviterCreature = g_game().getCreatureByID(pi.inviterCreatureId);
			auto inviter = inviterCreature ? inviterCreature->getPlayer() : nullptr;
			out += fmt::format("  bot='{}' inviter='{}' phase={} inMs={}\n",
				it != guidToIndex_.end() ? bots_[it->second].name : "?",
				inviter ? inviter->getName() : "(gone)",
				pi.phase == InvitePhase::HOLDING ? "HOLDING" : "ACCEPT_WAIT",
				pi.actAtMs - nowMs);
		}
		out += "[PINVITE] live invitee lists (leader -> bot invitees):\n";
		for (const auto& [id, p] : g_game().getPlayers()) {
			if (!p) continue;
			auto party = p->getParty();
			if (!party || party->getLeader() != p) continue;
			for (const auto& inv : party->getInvitees()) {
				if (inv && inv->isBotPlayer()) {
					out += fmt::format("  '{}' -> '{}'\n", p->getName(), inv->getName());
				}
			}
		}
		out += fmt::format("[PINVITE] counters: detected={} accepted={} declined(partyHunt={} "
			"holdExpired={} assembling={}) staleCleared={}\n",
			s_prv.detected, s_prv.accepted, s_prv.declinedPartyHunt,
			s_prv.declinedHoldExpired, s_prv.declinedAssembling, s_prv.staleCleared);
		botlog::debug("{}", out);
		return out;
	}

	// assemblies: dump the walk-in supervisor.
	if (command == "assemblies") {
		if (s_partyAssembly.empty()) {
			return fmt::format("No active assemblies. (rvEnable={} walked={} teleFallback={})",
				asmCfg_.enable ? "true" : "false", s_prv.asmWalked, s_prv.asmTeleFallback);
		}
		const int64_t nowMs = OTSYS_TIME();
		std::string out;
		for (const auto& [id, a] : s_partyAssembly) {
			std::string leaderName = "?";
			if (a.kind == RvKind::HUMAN_LED) {
				auto c = g_game().getCreatureByID(a.leaderCreatureId);
				if (c) leaderName = c->getName();
			} else if (auto it = guidToIndex_.find(a.leaderGuid); it != guidToIndex_.end()) {
				leaderName = bots_[it->second].name;
			}
			out += fmt::format("Assembly #{} kind={} leader='{}' anchor=({},{},{}) town={} ageMs={}\n",
				id, a.kind == RvKind::HUMAN_LED ? "human" : "bot", leaderName,
				a.anchor.x, a.anchor.y, a.anchor.z, townLabel(a.anchorTownId), nowMs - a.startedMs);
			for (const auto& m : a.members) {
				auto it = guidToIndex_.find(m.guid);
				const char* ph = m.phase == RvPhase::FINISHING ? "FINISHING"
					: m.phase == RvPhase::TRAVELLING ? "TRAVELLING"
					: m.phase == RvPhase::WALKING_IN ? "WALKING_IN"
					: m.phase == RvPhase::ARRIVED ? "ARRIVED" : "FAILED";
				if (it != guidToIndex_.end()) {
					const auto& mb = bots_[it->second];
					out += fmt::format("  '{}' phase={} phaseAgeMs={} pos=({},{},{}) dist={} state={}\n",
						mb.name, ph, nowMs - m.phaseSinceMs,
						mb.currentPos.x, mb.currentPos.y, mb.currentPos.z,
						std::max(std::abs(static_cast<int32_t>(mb.currentPos.x) - static_cast<int32_t>(a.anchor.x)),
						         std::abs(static_cast<int32_t>(mb.currentPos.y) - static_cast<int32_t>(a.anchor.y))),
						botStateName(mb.state));
				}
			}
		}
		botlog::debug("{}", out);
		return out;
	}

	// ---- partyinfo: Show all active party hunts ----
	if (command == "partyinfo") {
		if (s_partyHuntMembers.empty()) {
			return "No active party hunts.";
		}
		std::string result;
		for (const auto& [huntId, members] : s_partyHuntMembers) {
			auto leaderIt = s_partyHuntLeaderGuid.find(huntId);
			auto scriptIt = s_partyHuntScript.find(huntId);
			std::string leaderName = "?";
			std::string scriptName = "?";
			if (leaderIt != s_partyHuntLeaderGuid.end()) {
				auto lidx = guidToIndex_.find(leaderIt->second);
				if (lidx != guidToIndex_.end()) leaderName = bots_[lidx->second].name;
			}
			if (scriptIt != s_partyHuntScript.end()) {
				for (const auto& s : huntScripts_) {
					if (s.id == scriptIt->second) { scriptName = s.name; break; }
				}
			}
			auto dcIt = s_partyHuntDeathCount.find(huntId);
			auto kcIt = s_partyHuntKillCount.find(huntId);
			result += fmt::format("  Party #{}: leader={} script='{}' members={} kills={} deaths={}\n",
				huntId, leaderName, scriptName, members.size(),
				kcIt != s_partyHuntKillCount.end() ? kcIt->second : 0,
				dcIt != s_partyHuntDeathCount.end() ? dcIt->second : 0);
			for (uint32_t mguid : members) {
				auto midx = guidToIndex_.find(mguid);
				if (midx != guidToIndex_.end()) {
					auto& mb = bots_[midx->second];
					static const char* roleNames[] = {"none","TANK","HEALER","DPS_MAGE","DPS_RANGED","MONK"};
					const char* role = mb.partyRole < 6 ? roleNames[mb.partyRole] : "?";
					result += fmt::format("    {} (guid={}) level {} {} role={} state={}{} pos=({},{},{})\n",
						mb.name, mguid, mb.cachedLevel, vocShortName(getBaseVocation(mb.vocationId)), role, botStateName(mb.state),
						mb.hibernated ? " asleep" : "", mb.currentPos.x, mb.currentPos.y, mb.currentPos.z);
				}
			}
		}
		return fmt::format("Active party hunts ({}):\n{}", s_partyHuntMembers.size(), result);
	}

	// ---- partystop <name>: Dissolve a specific bot's party hunt ----
	if (command.size() > 10 && command.substr(0, 10) == "partystop ") {
		std::string targetName = command.substr(10);
		for (auto& bot : bots_) {
			if (strcasecmp(bot.name.c_str(), targetName.c_str()) == 0) {
				if (bot.partyHuntId == 0) {
					return fmt::format("Bot '{}' is not in a party hunt.", bot.name);
				}
				uint32_t phId = bot.partyHuntId;
				const std::string name = bot.name;
				dissolvePartyHunt(phId, "admin_stop");
				return fmt::format("Dissolved party hunt #{} for bot '{}'.", phId, name);
			}
		}
		return fmt::format("Bot '{}' not found.", targetName);
	}

	// ---- realism: #102 bed sleepers + disguised-rescue counters (batch 7) ----
	if (command == "realism") {
		return realismStatus();
	}

	// ---- danger: #96 learned hunt-danger zones (list|add|clear|check) ----
	if (command == "danger" || command.rfind("danger ", 0) == 0) {
		return dangerCommand(command.size() > 7 ? command.substr(7) : "");
	}

	// ---- spawngroups: #29 physical spawn groups + how many bots hunt each one now ----
	// multiHeld counts groups that more than one bot is hunting right now: after #29 the
	// pick paths keep it at 0 (party members share the leader's script and count once).
	if (command == "spawngroups") {
		std::map<std::string, std::vector<const HuntScript*>> groups;
		std::unordered_map<uint32_t, const HuntScript*> byId;
		for (const auto& s : huntScripts_) {
			byId[s.id] = &s;
			if (!s.isQuest && s.scriptCategory == "hunt") {
				groups[s.spawnGroup].push_back(&s);
			}
		}
		std::map<std::string, std::set<uint32_t>> hunters; // group -> distinct holders
		std::map<std::string, std::string> names; // group -> the bots there
		for (const auto& b : bots_) {
			if (b.huntScriptId == 0) {
				continue;
			}
			auto it = byId.find(b.huntScriptId);
			if (it == byId.end() || it->second->isQuest || it->second->scriptCategory != "hunt") {
				continue;
			}
			hunters[it->second->spawnGroup].insert(b.partyHuntId != 0 ? b.partyHuntId | 0x80000000u : b.guid);
			auto& there = names[it->second->spawnGroup];
			there += (there.empty() ? "" : ", ") + b.name;
		}
		size_t merged = 0, multiHeld = 0, held = 0;
		std::string lines;
		for (const auto& [key, members] : groups) {
			const size_t h = hunters.count(key) ? hunters[key].size() : 0;
			held += h > 0 ? 1 : 0;
			multiHeld += h > 1 ? 1 : 0;
			if (members.size() < 2 && h < 2) {
				continue;
			}
			merged += members.size() >= 2 ? 1 : 0;
			lines += fmt::format("  {} n={} hunters={}:", key, members.size(), h);
			for (const auto* s : members) {
				lines += fmt::format(" {}'{}'", s->id, s->name);
			}
			lines += h > 0 ? " -> " + names[key] + "\n" : "\n";
		}
		return fmt::format("[SPAWN_GROUPS] groups={} merged={} held={} multiHeld={}\n{}", groups.size(), merged, held, multiHeld, lines);
	}

	// ---- spawns [search]: the hunts and where their round starts. The search is an id or a part of the name.
	// /botspawn (bot_spawn.lua) reads these lines. ----
	if (command == "spawns" || command.rfind("spawns ", 0) == 0) {
		const std::string search = asLowerCaseString(command.length() > 7 ? command.substr(7) : "");
		std::map<uint32_t, const HuntScript*> found; // by id
		for (const auto& script : huntScripts_) {
			if (!script.patrolWaypoints.empty() && script.patrolWaypoints.front().pos.x != 0
				&& (asLowerCaseString(script.name).find(search) != std::string::npos || std::to_string(script.id) == search)) {
				found.emplace(script.id, &script);
			}
		}
		std::string lines;
		for (const auto& [id, script] : found) {
			const Position& at = script->patrolWaypoints.front().pos;
			lines += fmt::format("  script {} '{}' (town {}, level {}{}) at {},{},{}\n", id, script->name, townLabel(script->townId), script->levelMin,
				script->levelMax > 0 ? fmt::format("-{}", script->levelMax) : "+", at.x, at.y, at.z);
		}
		return found.empty() ? fmt::format("No hunt matches '{}'.", search) : fmt::format("{} hunt(s):\n{}", found.size(), lines);
	}

	// ---- whohunts [search]: who hunts where. The search is a part of a hunt's or a bot's name ----
	if (command == "whohunts" || command.rfind("whohunts ", 0) == 0) {
		const std::string search = asLowerCaseString(command.length() > 9 ? command.substr(9) : "");
		const auto matchesSearch = [&search](const std::string& name) {
			return asLowerCaseString(name).find(search) != std::string::npos;
		};
		// From the bot's own record, which a sleeping bot keeps; it has no Player in the game.
		const auto describe = [this](const BotState& bot) {
			return fmt::format("level {} {}, {}", bot.cachedLevel, vocShortName(getBaseVocation(bot.vocationId)), bot.hibernated ? "asleep" : "awake");
		};

		std::map<uint32_t, uint32_t> reserved(activeHunts_.begin(), activeHunts_.end()); // by hunt id
		std::string result;
		int matches = 0;
		for (const auto& [scriptId, botGuid] : reserved) {
			const auto script = std::ranges::find_if(huntScripts_, [id = scriptId](const auto& s) { return s.id == id; });
			const std::string scriptName = script != huntScripts_.end() ? script->name : "";
			bool wanted = matchesSearch(scriptName);
			std::string holder = "?";
			std::string details;
			if (const auto it = guidToIndex_.find(botGuid); it != guidToIndex_.end()) {
				const auto& bot = bots_[it->second];
				holder = bot.name;
				wanted = wanted || matchesSearch(bot.name);
				details = fmt::format(" {}, {}, {} kills", describe(bot), huntPhaseName(bot.huntPhase), bot.huntKillCount);
				if (const auto party = s_partyHuntMembers.find(bot.partyHuntId); bot.partyHuntId != 0 && party != s_partyHuntMembers.end()) {
					std::string others;
					for (const uint32_t guid : party->second) {
						const auto member = guidToIndex_.find(guid);
						if (guid == botGuid || member == guidToIndex_.end()) {
							continue;
						}
						const auto& other = bots_[member->second];
						wanted = wanted || matchesSearch(other.name);
						others += fmt::format("{}{} ({})", others.empty() ? "" : ", ", other.name, describe(other));
					}
					details += others.empty() ? "" : ", party with " + others;
				}
			}
			if (!wanted) {
				continue;
			}
			// scripts may read "(guid=<number>)"
			result += fmt::format("  script {} '{}' -> {} (guid={}){}\n", scriptId, scriptName, holder, botGuid, details);
			matches++;
		}
		// Quests hold no reservation (they are shared under a cooldown), so activeHunts_ says
		// nothing about who is running one. Report them by bot STATE instead, or this command
		// is blind to exactly the scripts the quest work is meant to be verified with.
		int questMatches = 0;
		for (const auto& s : huntScripts_) {
			if (!(s.isQuest || s.scriptCategory == "quest")) continue;
			bool wanted = matchesSearch(s.name);
			std::string runners;
			for (const auto& b : bots_) {
				if (b.huntScriptId != s.id) continue;
				wanted = wanted || matchesSearch(b.name);
				runners += fmt::format("{}{} ({})", runners.empty() ? "" : ", ", b.name, describe(b));
			}
			if (!wanted) continue;
			auto cdIt = s_questLastStart.find(s.id);
			const int64_t sinceSec = cdIt == s_questLastStart.end()
				? -1 : (OTSYS_TIME() - cdIt->second) / 1000;
			if (runners.empty() && sinceSec < 0) continue;
			result += fmt::format("  quest {} '{}' -> {} (lastStart={}s ago{})\n",
				s.id, s.name, runners.empty() ? "nobody" : runners,
				sinceSec < 0 ? 0 : sinceSec,
				botQuestOnCooldown(s.id) ? ", ON COOLDOWN" : "");
			questMatches++;
		}

		if (matches == 0 && questMatches == 0) {
			return search.empty() ? "No active hunt reservations." : fmt::format("No hunt or hunting bot matches '{}'.", search);
		}
		return fmt::format("Active hunts ({} reserved, {} quests):\n{}", matches, questMatches, result);
	}

	// ---- claimspawn <creatureId> [name...]: a real player claims the spawn they stand in ----
	// Detects the hunt script at the player's position (or by name), kicks the bot reserving
	// it, and reserves it for the player for 1h (in-memory). Available to ALL real players.
	if (command.substr(0, 10) == "claimspawn") {
		std::string args = command.length() > 11 ? command.substr(11) : "";
		uint32_t cid = 0;
		std::string nameArg;
		{
			size_t sp = args.find(' ');
			std::string idTok = (sp == std::string::npos) ? args : args.substr(0, sp);
			try { cid = std::stoul(idTok); } catch (...) { return "Invalid claim request."; }
			if (sp != std::string::npos) {
				nameArg = args.substr(sp + 1);
				size_t b = nameArg.find_first_not_of(" \t");
				size_t e = nameArg.find_last_not_of(" \t");
				nameArg = (b == std::string::npos) ? "" : nameArg.substr(b, e - b + 1);
			}
		}

		auto creature = g_game().getCreatureByID(cid);
		auto player = creature ? creature->getPlayer() : nullptr;
		if (!player) return "Could not resolve your character.";
		if (player->isBotPlayer()) return "Bots cannot claim spawns.";
		uint32_t ownerGuid = player->getGUID();
		std::string ownerName = player->getName();

		// BOT_AMBIENT_ROAM: stamp "this player is hunting" HERE, before any of the resolution or
		// cooldown checks that can bail out below. Typing the command is the announcement; whether
		// the engine can map their spawn to a known script, or whether an anti-grief cooldown eats
		// this particular attempt, is our bookkeeping and should not decide whether ambient
		// strangers wander into the spawn they are working. Outside a town this suppresses roam
		// injection around them for the same hour a claim would last.
		markPlayerHuntEngaged(ownerGuid);

		// Anti-grief cooldown (only successful claims stamp it — checked before any work)
		int64_t now = OTSYS_TIME();
		auto cdIt = lastClaimByGuid_.find(ownerGuid);
		if (cdIt != lastClaimByGuid_.end() && now - cdIt->second < PLAYER_CLAIM_COOLDOWN_MS) {
			int secLeft = static_cast<int>((PLAYER_CLAIM_COOLDOWN_MS - (now - cdIt->second)) / 1000) + 1;
			return fmt::format("Please wait {}s before claiming another spawn.", secLeft);
		}

		// Resolve the target script — explicit name, or geometry from the player's position
		const HuntScript* target = nullptr;
		if (!nameArg.empty()) {
			std::string needle = nameArg;
			std::transform(needle.begin(), needle.end(), needle.begin(), ::tolower);
			const HuntScript* exact = nullptr;
			std::vector<const HuntScript*> partial;
			for (const auto& s : huntScripts_) {
				if (s.scriptCategory != "hunt" || !s.enabled || s.patrolWaypoints.empty()) continue;
				std::string n = s.name;
				std::transform(n.begin(), n.end(), n.begin(), ::tolower);
				if (n == needle) { exact = &s; break; }
				if (n.find(needle) != std::string::npos) partial.push_back(&s);
			}
			if (exact) target = exact;
			else if (partial.size() == 1) target = partial[0];
			else if (partial.empty()) return fmt::format("No hunt spawn matches '{}' — nothing reserved, but you are now flagged as "
					"hunting for the next hour so ambient bots will stay away while you are outside a "
					"town. /cavebot release to clear.", nameArg);
			else {
				std::string list;
				for (size_t i = 0; i < partial.size() && i < 8; i++) list += fmt::format("  {}\n", partial[i]->name);
				return fmt::format("'{}' matches {} spawns — be more specific:\n{}", nameArg, partial.size(), list);
			}
		} else {
			int32_t bestDist = 0, runnerUpDist = 0;
			const HuntScript* runnerUp = nullptr;
			const HuntScript* best = detectClaimableScript(player->getPosition(), bestDist, runnerUp, runnerUpDist);
			if (!best || bestDist > PLAYER_CLAIM_MAX_DIST) {
				return "You are not standing in a recognized hunt spawn, so no spawn was reserved — but you are "
					   "now flagged as hunting for the next hour, so ambient bots will stay away while you "
					   "are outside a town. Use /cavebot release to clear it, or /cavebot claim <name> to "
					   "reserve a specific spawn.";
			}
			if (runnerUp && (runnerUpDist - bestDist) <= PLAYER_CLAIM_AMBIGUITY_SLACK) {
				return fmt::format("Ambiguous — you're between '{}' and '{}'. Use /cavebot claim <name>.", best->name, runnerUp->name);
			}
			target = best;
		}

		// Already claimed by a DIFFERENT player (direct script or spawnGroup sibling)?
		auto existing = playerClaims_.find(target->id);
		if (existing != playerClaims_.end() && now < existing->second.expiresAt && existing->second.guid != ownerGuid) {
			int minLeft = static_cast<int>((existing->second.expiresAt - now) / 60000) + 1;
			return fmt::format("'{}' is already claimed by {} (~{} min left).", target->name, existing->second.ownerName, minLeft);
		}
		if (!target->spawnGroup.empty()) {
			for (const auto& [sid, claim] : playerClaims_) {
				if (sid == target->id || now >= claim.expiresAt) continue;
				if (claim.spawnGroup == target->spawnGroup && claim.guid != ownerGuid) {
					int minLeft = static_cast<int>((claim.expiresAt - now) / 60000) + 1;
					return fmt::format("That spawn is already claimed by {} (~{} min left).", claim.ownerName, minLeft);
				}
			}
		}

		// One claim per player — release any previous claim this player holds (move semantics)
		for (auto it = playerClaims_.begin(); it != playerClaims_.end();) {
			if (it->second.guid == ownerGuid) it = playerClaims_.erase(it);
			else ++it;
		}

		// Record the claim FIRST, then kick — so abortHunt's recovery scan honors the claim (B1)
		PlayerSpawnClaim claim;
		claim.guid = ownerGuid;
		claim.ownerName = ownerName;
		claim.scriptId = target->id;
		claim.spawnGroup = target->spawnGroup;
		claim.expiresAt = now + PLAYER_CLAIM_DURATION_MS;
		playerClaims_[target->id] = claim;
		lastClaimByGuid_[ownerGuid] = now;

		std::string kickedName;
		bool kicked = kickSpawnHolder(*target, fmt::format("claimed by player {}", ownerName), kickedName);

		botlog::debug("[BotEngine] CLAIM: script {} '{}' by '{}' (guid={}) kicked='{}'",
			target->id, target->name, ownerName, ownerGuid, kicked ? kickedName : "");

		int durMin = static_cast<int>(PLAYER_CLAIM_DURATION_MS / 60000);
		if (kicked && !kickedName.empty())
			return fmt::format("Claimed '{}' for {} min. Kicked bot {} to temple.", target->name, durMin, kickedName);
		if (kicked)
			return fmt::format("Claimed '{}' for {} min. Cleared a stale reservation.", target->name, durMin);
		return fmt::format("Claimed '{}' for {} min. No bot was hunting it.", target->name, durMin);
	}

	// ---- releasespawn <creatureId>: owner releases their own claim (does NOT stamp cooldown) ----
	if (command.substr(0, 12) == "releasespawn") {
		std::string idTok = command.length() > 13 ? command.substr(13) : "";
		uint32_t cid = 0;
		try { cid = std::stoul(idTok); } catch (...) { return "Invalid release request."; }
		auto creature = g_game().getCreatureByID(cid);
		auto player = creature ? creature->getPlayer() : nullptr;
		if (!player) return "Could not resolve your character.";
		uint32_t ownerGuid = player->getGUID();
		// BOT_AMBIENT_ROAM: this is the explicit undo for the hunt flag as well. Without it a
		// player who mistyped a claim stays roam-suppressed for the full hour while the command
		// that exists to undo it silently does nothing — and since the flag is stamped even when
		// the claim fails to resolve, the mistyped case is precisely the one that needs a way out.
		playerHuntEngaged_.erase(ownerGuid);
		std::string names;
		int released = 0;
		for (auto it = playerClaims_.begin(); it != playerClaims_.end();) {
			if (it->second.guid == ownerGuid) {
				std::string sn;
				for (const auto& s : huntScripts_) { if (s.id == it->second.scriptId) { sn = s.name; break; } }
				if (!names.empty()) names += ", ";
				names += sn.empty() ? std::to_string(it->second.scriptId) : sn;
				it = playerClaims_.erase(it);
				released++;
			} else {
				++it;
			}
		}
		if (released == 0) return "You have no active spawn claim.";
		return fmt::format("Released your claim on {}.", names);
	}

	// ---- listclaims: show active player spawn-claims (god) ----
	if (command == "listclaims") {
		int64_t now = OTSYS_TIME();
		std::string out;
		int n = 0;
		for (auto it = playerClaims_.begin(); it != playerClaims_.end();) {
			if (now >= it->second.expiresAt) { it = playerClaims_.erase(it); continue; }
			std::string sn;
			for (const auto& s : huntScripts_) { if (s.id == it->second.scriptId) { sn = s.name; break; } }
			int minLeft = static_cast<int>((it->second.expiresAt - now) / 60000) + 1;
			out += fmt::format("  script {} '{}' -> {} (~{} min left){} group={}\n", it->second.scriptId, sn, it->second.ownerName, minLeft,
				it->second.autoClaim ? " auto" : "", it->second.spawnGroup);
			n++;
			++it;
		}
		if (n == 0) return "No active player spawn-claims.";
		return fmt::format("Active player spawn-claims ({}):\n{}", n, out);
	}

	// ---- clearclaim <name>: admin force-release a player spawn-claim (god) ----
	if (command.substr(0, 10) == "clearclaim") {
		std::string nameArg = command.length() > 11 ? command.substr(11) : "";
		size_t b = nameArg.find_first_not_of(" \t");
		size_t e = nameArg.find_last_not_of(" \t");
		nameArg = (b == std::string::npos) ? "" : nameArg.substr(b, e - b + 1);
		if (nameArg.empty()) return "Usage: clearclaim <hunt name>";
		std::string needle = nameArg;
		std::transform(needle.begin(), needle.end(), needle.begin(), ::tolower);
		int64_t now = OTSYS_TIME();
		std::vector<std::pair<uint32_t, std::string>> matches; // scriptId, name (currently-claimed only)
		for (const auto& [sid, claim] : playerClaims_) {
			if (now >= claim.expiresAt) continue;
			std::string sn;
			for (const auto& s : huntScripts_) { if (s.id == sid) { sn = s.name; break; } }
			std::string nl = sn;
			std::transform(nl.begin(), nl.end(), nl.begin(), ::tolower);
			if (nl == needle || nl.find(needle) != std::string::npos) matches.push_back({sid, sn});
		}
		if (matches.empty()) return fmt::format("No active claim matches '{}'.", nameArg);
		if (matches.size() > 1) {
			std::string list;
			for (auto& m : matches) list += fmt::format("  {}\n", m.second);
			return fmt::format("'{}' matches {} claims — be more specific:\n{}", nameArg, matches.size(), list);
		}
		playerClaims_.erase(matches[0].first);
		return fmt::format("Cleared player claim on '{}'.", matches[0].second);
	}

	// ---- party create <leaderCreatureId> <vocList>: Create party with bots ----
	// `party createbot` is the identical path with the real-player requirement lifted, so the
	// production formation code can be driven headlessly (a bot stands in for the human).
	if (command.substr(0, 13) == "party create " || command.substr(0, 16) == "party createbot ") {
		const bool allowBotLeader = (command.substr(0, 16) == "party createbot ");
		std::string args = command.substr(allowBotLeader ? 16 : 13);
		// Parse: <leaderCreatureId> <vocList>
		auto spacePos = args.find(' ');
		if (spacePos == std::string::npos) {
			return "Usage: party create <leaderCreatureId> <vocList>";
		}
		uint32_t leaderCreatureId = 0;
		try { leaderCreatureId = std::stoul(args.substr(0, spacePos)); }
		catch (...) { return "Invalid leader creature ID."; }

		std::string vocListStr = args.substr(spacePos + 1);
		// Lowercase for case-insensitive parsing
		std::transform(vocListStr.begin(), vocListStr.end(), vocListStr.begin(), ::tolower);

		// BOT_PARTY_INVITE_RENDEZVOUS grammar:
		//   party create <id> <vocList> [<min>,<max>] [teleport]
		// Parsed HERE rather than in Lua because both talkactions (/party and /cavebot party)
		// pass their raw argument string through unchanged, so one C++ parse covers both — and
		// the level range feeds findBotsForParty, which is C++ anyway.
		uint32_t minLevelOverride = 0;
		uint32_t maxLevelOverride = 0;
		bool forceTeleport = false;
		bool preferNear = false;

		// Trailing keywords, in any order:
		//   `teleport` — the escape hatch back to today's instant assembly.
		//   `near`     — #451: prefer bots close to the leader (World Chat LFG passes it; /party does not).
		for (bool stripped = true; stripped;) {
			stripped = false;
			for (const char* kw : { " teleport", "\tteleport", " near", "\tnear" }) {
				auto kwPos = vocListStr.rfind(kw);
				if (kwPos != std::string::npos && kwPos + std::strlen(kw) == vocListStr.size()) {
					(std::strstr(kw, "near") ? preferNear : forceTeleport) = true;
					vocListStr.erase(kwPos);
					stripped = true;
					break;
				}
			}
		}

		// `[min,max]` — an explicit window that REPLACES the level-derived one.
		if (auto lb = vocListStr.find('['); lb != std::string::npos) {
			auto rb = vocListStr.find(']', lb);
			auto comma = vocListStr.find(',', lb);
			if (rb == std::string::npos || comma == std::string::npos || comma > rb) {
				return "Bad level range. Use [min,max], e.g. /party ek,ed,ms [100,1500]";
			}
			try {
				minLevelOverride = std::stoul(vocListStr.substr(lb + 1, comma - lb - 1));
				maxLevelOverride = std::stoul(vocListStr.substr(comma + 1, rb - comma - 1));
			} catch (...) {
				return "Bad level range. Use [min,max], e.g. /party ek,ed,ms [100,1500]";
			}
			if (minLevelOverride == 0 || maxLevelOverride < minLevelOverride) {
				return fmt::format("Bad level range [{},{}] — min must be >= 1 and <= max.",
					minLevelOverride, maxLevelOverride);
			}
			vocListStr.erase(lb, rb - lb + 1);
		}
		// Trim whatever the removals left behind.
		while (!vocListStr.empty() && (vocListStr.back() == ' ' || vocListStr.back() == '\t')) {
			vocListStr.pop_back();
		}

		// Parse comma-separated vocation list
		std::vector<uint8_t> requestedVocs;
		std::stringstream ss(vocListStr);
		std::string token;
		while (std::getline(ss, token, ',')) {
			// Trim whitespace
			size_t s = token.find_first_not_of(" \t");
			size_t e = token.find_last_not_of(" \t");
			if (s == std::string::npos) continue;
			token = token.substr(s, e - s + 1);
			uint8_t voc = parseVocShorthand(token);
			if (voc == 0) {
				return fmt::format("Unknown vocation '{}'. Use: ek, ed, ms, rp, mk.", token);
			}
			requestedVocs.push_back(voc);
		}

		if (requestedVocs.empty()) {
			return "No vocations specified. Use: ek, ed, ms, rp, mk (comma-separated).";
		}
		// BOT_PARTY_INVITE_RENDEZVOUS: no size cap. Some quests need a full team, so the only
		// bound is how many eligible bots actually exist in the requested level range — the
		// reply below reports the shortfall rather than refusing up front.

		// Get leader player
		auto leaderCreature = g_game().getCreatureByID(leaderCreatureId);
		auto leaderPlayer = leaderCreature ? leaderCreature->getPlayer() : nullptr;
		if (!leaderPlayer) {
			return "Leader player not found.";
		}
		if (leaderPlayer->isBotPlayer() && !allowBotLeader) {
			return "Bot players cannot create parties.";
		}

		auto leaderPos = leaderPlayer->getPosition();
		uint32_t leaderLevel = leaderPlayer->getLevel();

		// Open tiles are only needed when we materialise everyone next to the leader. A walk-in
		// party needs no pre-cleared space, which is what makes a large quest party possible in
		// a temple doorway at all.
		const bool teleportAssembly = forceTeleport || !asmCfg_.enable;
		std::vector<Position> openTiles;
		if (teleportAssembly) {
			openTiles = findOpenTilesAround(leaderPos, static_cast<int32_t>(requestedVocs.size()));
			if (openTiles.size() < requestedVocs.size()) {
				return fmt::format("Not enough open space around you (need {} tiles, found {}). "
					"Drop the 'teleport' argument and they will walk to you instead.",
					requestedVocs.size(), openTiles.size());
			}
		}

		// Find bots for each requested vocation
		std::unordered_set<uint32_t> usedGuids;
		struct SelectedBot {
			uint32_t guid;
			uint8_t vocId;
		};
		std::vector<SelectedBot> selectedBots;

		// #296: a leader in Feyrist recruits no bot under FEYRIST_MIN_LEVEL (the #336 level rule; staging or
		// the teleport assembly would put it there without the journey's gate). Raises the range's floor.
		uint32_t partyMinLevel = minLevelOverride;
		if (findNearestTown(leaderPos) == FEYRIST_TOWN_ID) {
			const uint32_t rangeFloor = minLevelOverride > 0 ? minLevelOverride : leaderLevel * 2 / 3;
			if (rangeFloor < FEYRIST_MIN_LEVEL) {
				partyMinLevel = FEYRIST_MIN_LEVEL;
				botlog::debug("[FEYRIST_LEVEL_GATE] site=party_command leader='{}' lvl={} at=({},{},{}) min_level {} -> {}",
					leaderPlayer->getName(), leaderLevel, leaderPos.x, leaderPos.y, leaderPos.z, rangeFloor, FEYRIST_MIN_LEVEL);
			}
		}

		for (uint8_t vocId : requestedVocs) {
			auto candidates = findBotsForParty(vocId, leaderLevel, 1, usedGuids,
				partyMinLevel, maxLevelOverride, /*preferActive=*/true, /*hibernatedOnly=*/false,
				preferNear ? &leaderPos : nullptr);
			if (candidates.empty()) {
				// Undo any already-activated bots
				for (const auto& sel : selectedBots) {
					auto selIt = guidToIndex_.find(sel.guid);
					if (selIt != guidToIndex_.end()) {
						exitPartyMode(bots_[selIt->second]);
					}
				}
				return fmt::format("Could not find available {} within level range ({}-{}).",
					vocShortName(vocId), leaderLevel * 2 / 3, leaderLevel * 3 / 2);
			}
			usedGuids.insert(candidates[0]);
			selectedBots.push_back({candidates[0], vocId});
		}

		// Create party if leader doesn't have one
		auto party = leaderPlayer->getParty();
		if (!party) {
			party = Party::create(leaderPlayer);
			if (!party) {
				return "Failed to create party.";
			}
		}

		// Walk-in preparation: everything activateBotForParty does EXCEPT the summon teleport.
		// A hibernated recruit is woken with s_proximityWake TRUE, which is what makes
		// chooseWakePosition relocate it OFF-SCREEN from any observer near the leader — the whole
		// point being that nobody watches a party member pop into existence. It then walks in.
		auto prepareWalkInMember = [&](uint32_t guid) -> bool {
			auto it = guidToIndex_.find(guid);
			if (it == guidToIndex_.end()) return false;
			auto& mb = bots_[it->second];
			s_partyWasInactive[guid] = !mb.active;

			if (mb.hibernated) {
				s_forceWakeGuid = guid;   // bypass the density band for an explicit party wake
				s_proximityWake = true;   // ...but still wake OFF-SCREEN and walk in
				if (!wakeBot(guid)) return false;
			} else if (!mb.active) {
				if (!activateBot(guid)) return false;
			}
			auto mp = mb.getPlayer();
			if (!mp || mp->isRemoved()) return false;

			releasePartyMemberActivity(mb, "party_command");
			mp->health = mp->healthMax;
			mp->mana = mp->getMaxMana();
			g_game().addCreatureHealth(mp);
			g_game().addPlayerMana(mp);

			s_partyLeaderId[guid] = leaderCreatureId;
			s_partyPrevSecureMode[guid] = mp->secureMode;
			mp->setSecureMode(true);
			mb.state = BotAIState::IDLE;   // the assembly supervisor drives it from here
			mb.dwellUntil = 0;
			mb.activatedAt = 0;            // never let the 60s activation fallback teleport it
			return true;
		};

		// Activate bots and add to party
		std::string names;
		int32_t walkingIn = 0;
		for (size_t i = 0; i < selectedBots.size(); i++) {
			auto& sel = selectedBots[i];
			// CRASH FIX: openTiles is only populated for the teleport path. Indexing it in the
			// walk-in path read past the end of an EMPTY vector — undefined behaviour that
			// reported a formed party with no members and then segfaulted the server.
			if (teleportAssembly) {
				// A hibernated pick has no Player until it is woken, and activateBotForParty
				// refuses a bot without one: summon 'ek,ed ... teleport' then formed the party
				// with only one of the two (#91). Wake it first, as the walk-in path does.
				if (auto hIt = guidToIndex_.find(sel.guid); hIt != guidToIndex_.end() && bots_[hIt->second].hibernated) {
					s_forceWakeGuid = sel.guid;   // bypass the density band for an explicit party wake
					if (!wakeBot(sel.guid)) {
						botlog::debug("[PARTY_CREATE] wake failed guid={} voc={}", sel.guid, vocShortName(sel.vocId));
						continue;
					}
				}
				if (!activateBotForParty(sel.guid, leaderCreatureId, openTiles[i])) {
					botlog::debug("[PARTY_CREATE] activate failed guid={} voc={}", sel.guid, vocShortName(sel.vocId));
					continue;
				}
			} else if (!prepareWalkInMember(sel.guid)) {
				continue;
			}

			// Get the bot player to add to party
			auto botIt = guidToIndex_.find(sel.guid);
			if (botIt == guidToIndex_.end()) continue;
			auto& memberBot = bots_[botIt->second];
			auto botPlayer = memberBot.getPlayer();
			if (!botPlayer) continue;

			// Add to party (invite then join). Human-led parties join at commit time: the human is
			// watching the party list, and a party containing a real player is sweep-proof.
			party->invitePlayer(botPlayer);
			if (!party->joinParty(botPlayer)) continue;

			if (!teleportAssembly) {
				enrollHumanLedMember(memberBot, leaderPlayer);
				walkingIn++;
			}

			if (!names.empty()) names += ", ";
			names += botPlayer->getName();
			names += " (";
			names += vocShortName(sel.vocId);
			names += ")";
		}

		if (names.empty()) {
			return "Could not bring any bot into the party (all candidates failed to wake/join).";
		}

		// Enable shared experience
		party->setSharedExperience(leaderPlayer, true);

		botlog::debug("[BotEngine] Party created by '{}' with {} bots: {}",
			leaderPlayer->getName(), selectedBots.size(), names);

		// Shared exp cannot activate across a wide requested range — say so rather than let it
		// look broken. Canary's window is ceil(highest/mult) .. floor(lowest*mult).
		std::string shareWarn;
		if (minLevelOverride > 0 && maxLevelOverride > 0) {
			const float mult = g_configManager().getFloat(PARTY_SHARE_RANGE_MULTIPLIER);
			if (mult > 0.0f && static_cast<float>(maxLevelOverride) / mult
			    > static_cast<float>(minLevelOverride) * mult) {
				shareWarn = fmt::format(" Note: shared exp needs all levels within a x{:.1f} band, "
					"so [{},{}] is too wide — the party forms but shared exp stays inactive.",
					mult, minLevelOverride, maxLevelOverride);
			}
		}
		if (walkingIn > 0) {
			return fmt::format("Party formed — {} bot(s) on their way (they wake off-screen and "
				"walk to you): {}.{} Say '/cavebot party leave' to dismiss.",
				walkingIn, names, shareWarn);
		}
		return fmt::format("Party formed! Bots: {}.{} Say '/cavebot party leave' to dismiss.",
			names, shareWarn);
	}

	// ---- party leave <leaderCreatureId>: Dismiss all party bots ----
	if (command.substr(0, 12) == "party leave ") {
		uint32_t leaderCreatureId = 0;
		try { leaderCreatureId = std::stoul(command.substr(12)); }
		catch (...) { return "Invalid leader creature ID."; }

		int32_t dismissed = 0;
		// Find all bots following this leader
		std::vector<uint32_t> toExit;
		for (const auto& [guid, leaderId] : s_partyLeaderId) {
			if (leaderId == leaderCreatureId) {
				toExit.push_back(guid);
			}
		}

		for (uint32_t guid : toExit) {
			auto it = guidToIndex_.find(guid);
			if (it != guidToIndex_.end()) {
				exitPartyMode(bots_[it->second]);
				dismissed++;
			}
		}

		if (dismissed > 0) {
			botlog::debug("[BotEngine] Party dismissed: {} bots by leader creature {}",
				dismissed, leaderCreatureId);
			return fmt::format("Dismissed {} party bot(s).", dismissed);
		}
		return "No party bots found.";
	}

	if (refusesResidentCommand(botName, command)) {
		return fmt::format("Bot '{}' is a resident of a starter island: it only takes status, pos, why, hibernate, wake, pin, debug and log commands.", botName);
	}

	// Hibernation per-bot commands: handled before the live-player loop so they work
	// even when the bot is hibernated (no Player in g_game()).
	if (command == "hibernate" || command == "wake") {
		for (auto& bot : bots_) {
			if (bot.name != botName) continue;
			if (command == "hibernate") {
				if (bot.hibernated) return fmt::format("Bot '{}' is already hibernated.", botName);
				s_hibernatePath = "admin"; // #275: explicit, not held by the in-view guard
				// #276: naming the bot is the one path that hibernates a pinned bot. The pin stays.
				const bool pinned = s_debugPinned.count(bot.guid) > 0;
				return hibernateBot(bot.guid)
					? fmt::format("Bot '{}' hibernated{}.", botName,
						pinned ? " (still pinned: it will not wake by itself; `wake` brings it back pinned)" : "")
					: fmt::format("Bot '{}' could not be hibernated (in-flight death?).", botName);
			} else { // wake
				if (!bot.hibernated) return fmt::format("Bot '{}' is already awake.", botName);
				// Explicit admin wake: bypass the density gate (single-shot flag).
				s_forceWakeGuid = bot.guid;
				s_proximityWake = false;  // EXPLICIT /cavebot wake — no off-screen relocation/sparkle
				return wakeBot(bot.guid)
					? fmt::format("Bot '{}' woken at ({},{},{}).", botName,
						bot.currentPos.x, bot.currentPos.y, bot.currentPos.z)
					: fmt::format("Bot '{}' could not be woken (DB load failed).", botName);
			}
		}
		return fmt::format("Bot '{}' not found.", botName);
	}

	// Hibernated-bot handling: status returns a brief preserved-state summary; partyhunt
	// is allowed because tryStartPartyHunt handles waking internally; other commands
	// require a wake first (live Player needed for navigation/combat ops).
	for (auto& bot : bots_) {
		if (bot.name != botName) continue;
		if (bot.hibernated) {
			// #27: a bed sleeper IS hibernated (it lies on the bed with no body in the world), so its
			// bed status / bed timer / bed wake must be served here, before the generic "wake first".
			if (command == "bed status") {
				return bedSleepStatus(bot);
			}
			if (command == "bed wake") {
				return forceBedWake(bot);
			}
			if (command == "bedlogout") { // the virtual twin for a hibernated bot
				return forceBedLogout(bot);
			}
			if (command.rfind("bed timer ", 0) == 0) {
				auto it = bedSleepers_.find(bot.guid);
				if (it == bedSleepers_.end()) return "not sleeping";
				const int32_t secs = std::max(0, std::atoi(command.c_str() + 10));
				it->second.untilMs = OTSYS_TIME() + secs * 1000LL;
				return fmt::format("bed timer: wakes in {}s", secs);
			}
			// PERF HARNESS: `probe on` is allowed through for the same reason partyhunt is --
			// it handles the wake itself. Waking here and BREAKING (rather than returning) hands
			// the now-awake bot to the normal per-bot handler below, which does the actual
			// arming. Without this the harness could never arm a probe at all: at steady state
			// essentially every bot is hibernated, which is precisely when the command is needed.
			if (command == "probe on" || command == "probe watch on") {
				s_forceWakeGuid = bot.guid;   // explicit admin wake: bypass the density gate
				s_proximityWake = false;      // no off-screen relocation or login sparkle
				// `probe on` pins the bot anyway (below); pin it BEFORE the wake so debug isolation
				// (#124), which refuses to wake unpinned bots, lets this one through.
				const bool pinForWake = command == "probe on" && s_debugPinned.insert(bot.guid).second;
				if (!wakeBot(bot.guid)) {
					if (pinForWake) {
						s_debugPinned.erase(bot.guid);
						debugIsolateAfterUnpin(bot.guid, "probe on wake failed");
					}
					return fmt::format("Bot '{}' could not be woken to act as a probe (DB load failed{}).",
						botName, debugIsolate_ ? " or refused by debug isolation" : "");
				}
				break;
			}
			// `probe off` and `probe status` need no live Player -- answer them here rather than
			// forcing a pointless wake.
			if (command == "probe off") {
				s_probeBots.erase(bot.guid);
				s_debugPinned.erase(bot.guid);
				debugIsolateAfterUnpin(bot.guid, "probe off");
				if (auto pl = bot.getPlayer()) { pl->setSyntheticCastViewers(0); }
				return fmt::format("Bot '{}' probe OFF (was hibernated).", botName);
			}
			if (command == "probe status") {
				return fmt::format("Bot '{}' HIBERNATED, probe={} pinned={}", botName,
					s_probeBots.count(bot.guid) ? "yes" : "no",
					s_debugPinned.count(bot.guid) ? "yes" : "no");
			}
			// #307: per-bot queries that need no body answer from the preserved state instead of "wake
			// first" (which would also have been the wrong advice: waking a pinned bot to read its pin).
			if (command == "pin status") {
				const auto skipIt = s_pinHibSkips.find(bot.guid);
				botlog::debug("[PIN] status bot='{}' guid={} hibernated=1 pinned={}", botName, bot.guid,
					s_debugPinned.count(bot.guid) ? 1 : 0);
				return fmt::format("Bot '{}' HIBERNATED pinned={} (total pinned={}) hibSkips={} hibSkipsTotal={}{}",
					botName, s_debugPinned.count(bot.guid) ? "yes" : "no", s_debugPinned.size(),
					skipIt == s_pinHibSkips.end() ? 0 : skipIt->second.count, s_pinHibSkipsTotal,
					s_debugPinned.count(bot.guid) ? " (stays asleep until `wake`, then pinned)" : "");
			}
			if (command == "pin off") {
				const bool was = s_debugPinned.erase(bot.guid) > 0;
				debugIsolateAfterUnpin(bot.guid, "pin off");
				s_pinHibSkips.erase(bot.guid);
				botlog::debug("[PIN] off bot='{}' guid={} hibernated=1 was={}", botName, bot.guid, was ? 1 : 0);
				return fmt::format("Bot '{}' unpinned{} (hibernated: it wakes by the normal rules again).", botName,
					was ? "" : " (it was not pinned)");
			}
			if (command == "pos") {
				return fmt::format("Bot '{}': ({},{},{}) state={} HIBERNATED", botName,
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, botStateName(bot.state));
			}
			// #40: the planner's last decisions are readable while hibernated too (the virtual twin records).
			if (command == "why" || command.rfind("why ", 0) == 0) {
				return whyReport(bot, command.size() > 4 ? std::string_view(command).substr(4) : std::string_view());
			}
			if (command == "status") {
				return fmt::format("Bot '{}' is HIBERNATED at ({},{},{}). Preserved: state={} hunt=[script={} phase={} kills={}] partyHuntId={} pinned={}. Use 'wake' to resume.",
					botName, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
					botStateName(bot.state),
					bot.huntScriptId, static_cast<int>(bot.huntPhase), bot.huntKillCount,
					bot.partyHuntId, s_debugPinned.count(bot.guid) ? "yes" : "no");
			}
			if (command == "partyhunt" || (command.size() > 10 && command.substr(0, 10) == "partyhunt ")) {
				// Hibernated initiator → tryStartPartyHunt dispatches to virtualTryStartPartyHunt.
				// The party forms virtually (no wake). For admin/spectator use we then call
				// wakeBot to trigger the cascade and make the team visible.
				if (bot.partyHuntId > 0) {
					return fmt::format("Bot '{}' already in party hunt #{} {}.", botName, bot.partyHuntId, partyHuntMemberNames(bot.partyHuntId, bot.guid));
				}
				int32_t forceScriptId = -1; // BOT_PARTY_CAP: -1 = "admin, no script" so the cap bypass can tell an
				                     // operator command from an autonomous roll (which passes 0).
				                     // Downstream consumers all test > 0, so -1 behaves as "none".
				if (command.size() > 10) {
					try { forceScriptId = std::stoi(command.substr(10)); } catch (...) {}
				}
				if (tryStartPartyHunt(bot, forceScriptId)) {
					uint32_t partyId = bot.partyHuntId;
					uint32_t scriptId = bot.huntScriptId;
					// Trigger wake cascade so the operator can immediately spectate.
					// Explicit wake — arm the density-gate bypass (the EK is normally
					// hibernated AT its hunt area, >midRadius from every anchor, so the
					// band rule would deterministically gate this and the team would
					// never materialize while the message claimed "woken").
					bool spectateWoken = true;
					if (bot.hibernated) {
						s_forceWakeGuid = bot.guid;
						s_proximityWake = false;  // EXPLICIT spectate wake — operator wants the EK now, not walking in
						spectateWoken = wakeBot(bot.guid);
					}
					return fmt::format("Bot '{}' started party hunt #{} (script={}{}) {}.",
						botName, partyId, scriptId,
						spectateWoken ? ", woken for spectating" : ", WAKE FAILED — use '/cavebot <name> wake'",
						partyHuntMemberNames(partyId, bot.guid));
				}
				return fmt::format("Bot '{}' failed to start party hunt (no ED available or no eligible scripts).", botName);
			}
			return fmt::format("Bot '{}' is hibernated. Use '/cavebot {} wake' first (answered asleep: status, pos, pin status, "
				"pin off, probe status, probe off, bed status).", botName, botName);
		}
		break;
	}

	for (auto& bot : bots_) {
		auto player = bot.getPlayer();
		if (!player || player->getName() != botName) continue;

		const char* stateStr = botStateName(bot.state);

		// ---- debug ...: per-bot debug stream control ----
		// debug on | debug off | debug snapshot <ms> | debug grid on|off | debug events on|off | debug status
		if (command == "debug" || command.substr(0, 6) == "debug ") {
			std::string rest = command.size() > 6 ? command.substr(6) : "";
			return dbgHandleCommand(&bot, rest);
		}

		// ---- #346 test hook: setlevel N -- Player::setLevel (stock; the level only, like Lua's
		// player:setLevel without the experience), then the same sync the tick runs, so the
		// [LEVEL_SYNC] line and the re-gate happen at once. Memory only until the next save: set it
		// back when done. Bots never level from experience (Player::addExperience skips them).
		// #354: `setlevel N nosync` skips that sync, so the awake tick is what notices the change
		// ([LEVEL_SYNC] ... site=tick): the path a level change from any other code takes.
		if (command.size() > 9 && command.substr(0, 9) == "setlevel ") {
			const int32_t lvl = std::atoi(command.c_str() + 9);
			if (lvl < 1 || lvl > 2000) {
				return "Usage: /cavebot <bot> setlevel <1..2000> [nosync]";
			}
			const bool noSync = command.find(" nosync") != std::string::npos;
			const uint32_t was = player->getLevel();
			player->setLevel(static_cast<uint32_t>(lvl));
			player->sendStats();
			if (noSync) {
				return fmt::format("Bot '{}' level {} -> {} (memory only; no sync: the awake tick logs [LEVEL_SYNC] site=tick; "
					"cachedLevel={} until then). Set it back with setlevel {}.", botName, was, lvl, bot.cachedLevel, was);
			}
			syncBotLevel(bot, *player, "setlevel");
			return fmt::format("Bot '{}' level {} -> {} (memory only; cachedLevel={}). Set it back with setlevel {}.", botName, was,
				lvl, bot.cachedLevel, was);
		}

		// ---- BOT_SUPPLY_REALISM manual triggers ----
		// The automatic paths are chance- and interval-gated, which makes them slow to observe on
		// purpose. These fire the same code with those two gates skipped, so a behaviour can be
		// exercised on demand. Everything that would make the action ILLEGAL still applies (item
		// missing, spell on cooldown, bot hunting), and the reason comes back in the reply rather
		// than failing silently.
		// ---- house [<houseId>] / houseinfo [<houseId>|near] ----
		// Same role `fish` and `advstone dummy` play: exercise the feature deterministically while
		// the population-wide roll is still 0. An explicit id skips the sampler, which is how a
		// specific interior (one with a known dummy, one with a known locker) gets tested — and
		// houseinfo is what confirms the harvest actually saw that furniture, including whether a
		// house's own door is one the planner treats as key-locked.
		// ---- #27 bed [<houseId>] | bed wake | bed status ----
		// `bed` is `house bed`: walk into a bot house on this floor with a free bed and lie down
		// in it (then hibernate on it). `bed wake` ends the sleep now; `bed status` reports it.
		if (command == "bed status") {
			return bedSleepStatus(bot);
		}
		// `bedlogout`: diagnosis only -- the bed logout's own code for this one bot, no roll.
		if (command == "bedlogout") {
			return forceBedLogout(bot);
		}
		if (command == "bed wake") {
			return forceBedWake(bot);
		}
		// `bed timer <secs>`: the sleeper wakes through its own timer in <secs> (the natural path).
		if (command.rfind("bed timer ", 0) == 0) {
			auto it = bedSleepers_.find(bot.guid);
			if (it == bedSleepers_.end()) return "not sleeping";
			const int32_t secs = std::max(0, std::atoi(command.c_str() + 10));
			it->second.untilMs = OTSYS_TIME() + secs * 1000LL;
			return fmt::format("bed timer: wakes in {}s", secs);
		}
		if (command == "bed" || command.rfind("bed ", 0) == 0) {
			const std::string id = command.size() > 4 ? command.substr(4) : "";
			return forceHouseVisit(bot, id.empty() ? "bed" : id + " bed");
		}
		// ---- #104 rescue: run the engine's teleport-home rescue now, through the disguise gate ----
		if (command == "rescue") {
			if (bot.hibernated || !bot.getPlayer()) return "rescue: bot is hibernated (no body to move)";
			const Position before = bot.getPlayer()->getPosition();
			teleportToTemple(bot, /*rescue=*/true);
			const bool deferred = pendingRescues_.count(bot.guid) > 0;
			const Position after = bot.getPlayer()->getPosition();
			return fmt::format("rescue: {} from=({},{},{}) now=({},{},{})", deferred ? "deferred (watched)" : "done",
				before.x, before.y, before.z, after.x, after.y, after.z);
		}
		if (command == "house" || command.rfind("house ", 0) == 0) {
			const size_t sp = command.find(' ');
			return forceHouseVisit(bot, sp == std::string::npos ? "" : command.substr(sp + 1));
		}
		if (command == "houseexit" || command.rfind("houseexit ", 0) == 0) { //
			const size_t sp = command.find(' ');
			return describeHouseExit(bot, sp == std::string::npos ? "" : command.substr(sp + 1));
		}
		if (command == "houseinfo" || command.rfind("houseinfo ", 0) == 0) {
			const size_t sp = command.find(' ');
			return describeHouseInterior(bot, sp == std::string::npos ? "" : command.substr(sp + 1));
		}
		if (command == "event" || command.rfind("event ", 0) == 0) {
			const size_t sp = command.find(' ');
			return eventBotCommand(bot, sp == std::string::npos ? "" : command.substr(sp + 1));
		}
		if (command.rfind("efficiency", 0) == 0) { // tests
			return efficiencyBotCommand(bot, command.size() > 11 ? command.substr(11) : std::string());
		}
		if (command == "shrine" || command.rfind("shrine ", 0) == 0) {
			const size_t sp = command.find(' ');
			return forceShrineVisit(bot, sp == std::string::npos ? "" : command.substr(sp + 1));
		}
		if (command == "fish") {
			std::string msg;
			return forceFishingTrip(bot, msg)
				? fmt::format("Bot '{}' {}.", bot.name, msg)
				: fmt::format("Bot '{}' cannot fish: {}.", bot.name, msg);
		}
		// Ice fishing is waypoint-driven (a `fish:` extra_data marker on a hunt stand), so unlike
		// `fish` there is no spot index to consult. Two forms:
		//   fishice            work the ice next to the bot
		//   fishice waypoint   jump to the nearest `fish:` waypoint and work that
		// Both run until the hole closes, so one call shows the whole pick -> cast -> transform
		// cycle. `icefish` is accepted as an alias — both orderings get typed.
		if (command == "fishice" || command == "icefish"
		    || command.rfind("fishice ", 0) == 0 || command.rfind("icefish ", 0) == 0) {
			const size_t sp = command.find(' ');
			const std::string arg = (sp == std::string::npos) ? "" : command.substr(sp + 1);
			if (!arg.empty() && arg != "waypoint" && arg != "wp") {
				return fmt::format("Usage: fishice [waypoint] — got '{}'", arg);
			}
			return fmt::format("Bot '{}' {}.", bot.name,
				forceIceFish(bot, /*useWaypoint=*/!arg.empty()));
		}
		if (command == "eat") {
			std::string msg = "unknown";
			return tryEatFood(bot, /*force=*/true, &msg)
				? fmt::format("Bot '{}' {}.", bot.name, msg)
				: fmt::format("Bot '{}' did not eat: {}.", bot.name, msg);
		}
		// `potion` defaults to mana (the common test); `potion health` for the other kind.
		if (command == "potion" || command.substr(0, 7) == "potion ") {
			const bool wantHealth = command.size() > 7 && command.substr(7) == "health";
			std::string msg = "unknown";
			return tryDrinkPotion(bot, /*force=*/true, /*preferMana=*/!wantHealth, &msg)
				? fmt::format("Bot '{}' {}.", bot.name, msg)
				: fmt::format("Bot '{}' did not drink: {}.", bot.name, msg);
		}
		if (command == "rune") {
			std::string msg = "unknown";
			return tryCraftRune(bot, /*force=*/true, &msg)
				? fmt::format("Bot '{}' conjured: {}.", bot.name, msg)
				: fmt::format("Bot '{}' did not conjure: {}.", bot.name, msg);
		}
		// `support` forces one ambient cast; `supportlist` shows the whole pool and why each
		// entry is or is not castable right now. The forced cast still refuses while hunting —
		// that exclusion is the feature's scope, not pacing — so a "did not cast" answer on a
		// hunting bot is correct, not a bug.
		if (command == "support") {
			std::string msg = "unknown";
			return trySupportSpell(bot, /*force=*/true, &msg)
				? fmt::format("Bot '{}' cast: {}.", bot.name, msg)
				: fmt::format("Bot '{}' did not cast: {}.", bot.name, msg);
		}
		// Whole fishing run in one line, including the self-defense sub-state. This is the
		// acceptance surface for "does it fight back and then go back to fishing" — the phase,
		// the target it is fighting and the combat time owed back are otherwise invisible.
		// ---- BOT_AMBIENT_ROAM per-bot debug ----
		if (command == "roamcast on" || command == "roamcast off" || command == "roamcast status") {
			if (command == "roamcast on") roamCastMuted_.erase(bot.guid);
			else if (command == "roamcast off") roamCastMuted_.insert(bot.guid);
			return fmt::format("Bot '{}': roam cast digest {}.", bot.name,
				roamCastMuted_.count(bot.guid) ? "OFF (muted)" : "ON");
		}
		if (command == "roam status") {
			auto rit = s_roam.find(bot.guid);
			if (rit == s_roam.end()) {
				return fmt::format("Bot '{}': no roam session (ledgered={}).",
					bot.name, s_roamLedger.count(bot.guid) ? "yes" : "no");
			}
			const auto& r = rit->second;
			return fmt::format("Bot '{}': roam {} legs={} dest=({},{},{}) home=({},{},{}) "
				"age={}s fails={}{}{}",
				bot.name, r.phase == RoamPhase::WALKING ? "WALKING" : "DWELLING", r.legs,
				r.dest.x, r.dest.y, r.dest.z, r.homePos.x, r.homePos.y, r.homePos.z,
				(OTSYS_TIME() - r.startedMs) / 1000, r.failStreak,
				r.suspended ? " SUSPENDED" : "", r.defendTargetId ? " FIGHTING" : "");
		}
		if (command == "roam end") {
			if (!isRoaming(bot.guid)) return fmt::format("Bot '{}': not roaming.", bot.name);
			endRoamSession(bot, RoamEnd::INVARIANT);
			return fmt::format("Bot '{}': roam session ended.", bot.name);
		}
		if (command == "roamregion") {
			// Region is keyed on the anchor, not on the bot — report the one this bot would use.
			Position anchor = roamDebugAnchor_;
			int32_t best = anchor.x > 0 ? std::max(
				std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(anchor.x)),
				std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(anchor.y))) : INT32_MAX;
			for (const auto& a : roamAnchorPts_) {  // must match live roam targeting, not the camera list
				const int32_t d = std::max(
					std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(a.x)),
					std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(a.y)));
				if (d < best) { best = d; anchor = a; }
			}
			if (anchor.x == 0) return "[ROAM] no anchor (set one with /cavebot _global roamanchor)";
			const auto* reg = getRoamRegion(anchor);
			if (!reg) return fmt::format("[ROAM] no region at ({},{},{}) — barren, or the "
				"one-cold-build-per-tick budget deferred it; retry", anchor.x, anchor.y, anchor.z);
			std::map<int, int> perZ;
			for (const auto& p : reg->dests) perZ[p.z]++;
			std::string zs;
			for (auto& [z, n] : perZ) zs += fmt::format(" z{}={}", z, n);
			return fmt::format("[ROAM] region anchor=({},{},{}) dests={} cells={} portals={} "
				"build={}ms cache={}/{} floors:{}",
				anchor.x, anchor.y, anchor.z, reg->dests.size(), reg->cells, reg->portals,
				reg->buildMs, roamReachHits_, roamReachMisses_, zs);
		}

		if (command == "fishinfo") {
			auto fit = s_fishing.find(bot.guid);
			if (fit == s_fishing.end()) {
				return fmt::format("Bot '{}': no fishing run.", bot.name);
			}
			const auto& run = fit->second;
			const int64_t now = OTSYS_TIME();
			const char* phase = run.phase == FishPhase::TRAVEL ? "TRAVEL"
				: (run.phase == FishPhase::FISHING ? "FISHING" : "RETURNING");
			std::string tgt = "none";
			if (run.defendTargetId != 0) {
				auto c = g_game().getCreatureByID(run.defendTargetId);
				tgt = fmt::format("{} (id={}, {}s in)", c ? c->getName() : "gone",
					run.defendTargetId, (now - run.defendSinceMs) / 1000);
			}
			return fmt::format(
				"Bot '{}': fish phase={} casts={} left={}s stand=({},{},{}) water=({},{},{}) | "
				"defend target={} kills={} owed={}s",
				bot.name, phase, run.casts, (run.until - now) / 1000,
				run.stand.x, run.stand.y, run.stand.z, run.water.x, run.water.y, run.water.z,
				tgt, run.defendKills, run.defendOwedMs / 1000);
		}
		if (command == "supportlist") {
			const std::string out = describeSupportPool(bot);
			botlog::debug("{}", out);
			return out;
		}
		// #197 test hooks: `gear` = what the bot wears (id:tier per slot, imbuements, potions in the
		// bag), `gear refresh` re-runs equipBot first; `monk` = harmony / Serene / virtue.
		if (command == "gear" || command == "gear refresh") {
			if (command == "gear refresh" && bot.getPlayer()) {
				equipBot(bot, /*preserveBackpack=*/true);
			}
			const std::string out = describeBotGear(bot);
			botlog::debug("{}", out);
			return out;
		}
		if (command == "monk") {
			const std::string out = describeMonk(bot);
			botlog::debug("{}", out);
			return out;
		}
		if (command.rfind("monkdrill ", 0) == 0) {
			const std::string out = monkDrillCommand(bot, command.substr(10));
			botlog::debug("[MONK] {}", out);
			return out;
		}
		// Reports the idle clock the rune gate reads. `rune` bypasses that gate, so without this
		// there is no way to see WHY an unforced conjure is not happening.
		if (command == "idleclock") {
			const auto it = s_idleStationary.find(bot.guid);
			const bool running = it != s_idleStationary.end() && it->second.since != 0;
			return fmt::format("Bot '{}': idle={} for {}ms, fishing={}, rune gate {} (needs 10000ms idle or fishing)",
				bot.name, running ? "yes" : "no",
				running ? OTSYS_TIME() - it->second.since : 0,
				isAmbientFishing(bot.guid) ? "yes" : "no",
				(isAmbientFishing(bot.guid) || isIdleInPlaceFor(bot, 10000)) ? "OPEN" : "CLOSED");
		}

		// ---- #40 why [hunt|poi|reroll]: the planner's last decisions, refusals and inferred outcomes ----
		if (command == "why" || command.rfind("why ", 0) == 0) {
			return whyReport(bot, command.size() > 4 ? std::string_view(command).substr(4) : std::string_view());
		}

		// ---- status: Full state report ----
		if (command == "status") {
			static const char* huntPhaseNames[] = { "PREPARING", "TRAVEL_TO", "PATROLLING", "LEAVING", "RESUPPLYING" };
			std::string huntInfo = "none";
			if (bot.huntScriptId > 0) {
				auto hpIdx = static_cast<uint8_t>(bot.huntPhase);
				const char* hpStr = hpIdx < 5 ? huntPhaseNames[hpIdx] : "?";
				std::string scriptName;
				for (const auto& s : huntScripts_) {
					if (s.id == bot.huntScriptId) { scriptName = s.name; break; }
				}
				huntInfo = fmt::format("script={} '{}' phase={} kills={} wp={}", bot.huntScriptId,
					scriptName, hpStr, bot.huntKillCount, bot.huntWaypointIdx);
			}
			return fmt::format("Bot '{}': state={} pos=({},{},{}) active={} town={}({}) voc={} hp={}/{} mana={}/{} hunt=[{}] target={} fc={} travel={}",
				botName, stateStr,
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
				bot.active ? "yes" : "no",
				bot.townName.empty() ? "none" : bot.townName, bot.townId, bot.vocationId,
				player->getHealth(), player->getMaxHealth(),
				player->getMana(), player->getMaxMana(),
				huntInfo,
				bot.huntTargetId > 0 ? "yes" : "no",
				static_cast<int>(bot.fcState),
				bot.travelDestTownId > 0 ? fmt::format("town={} phase={}", bot.travelDestTownId, bot.travelPhase) : "none");
		}

		// ---- pos: Short position report ----
		if (command == "pos") {
			return fmt::format("Bot '{}': ({},{},{}) state={}", botName,
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, stateStr);
		}

		// ---- endhunt: force hunt-time expiration so PATROLLING transitions to LEAVING
		// (TEMP debug command — used to test hibernate/wake handoff in LEAVING/RESUPPLYING
		// phases without waiting 30-180 min for natural hunt expiration)
		//
		// NO LONGER IMMEDIATE for an ordinary hunt. Since 2026-08-05 doHuntPatrol only acts on the
		// clock once the patrol lap has closed (huntWaypointIdx >= patrolWaypoints.size()), so this
		// marks the hunt ready to leave and the transition happens at the end of the current lap.
		// Deliberately NOT jumping the cursor to the lap end here: that would enter travel_from with
		// the bot standing somewhere else, which is precisely the bug the lap-boundary change fixes,
		// reintroduced inside the debug path. Quests still transition on the next tick.
		// `endhunt now` (#193 test hook): enter LEAVING on this tick, wherever the bot stands. The
		// lap-boundary deferral above exists for realism; a team-return test needs a deterministic
		// hunt end, and LEAVING from mid-patrol is a legitimate (if less pretty) return start.
		if (command == "endhunt now") {
			if (bot.huntScriptId == 0 || bot.hibernated || bot.state != BotAIState::HUNTING) {
				return fmt::format("Bot '{}' is not hunting awake (state={} hibernated={}).", botName,
					botStateName(bot.state), bot.hibernated ? 1 : 0);
			}
			// #413: already on the way home (or past it). beginHuntPhase(LEAVING) would reset the cursor to
			// wp 1 wherever the bot stands -- mid-leg that is a ROUTE_TOOFAR abort and a temple teleport.
			if (bot.huntPhase == HuntPhase::LEAVING || bot.huntPhase == HuntPhase::RESUPPLYING) {
				botlog::debug("[CMD_ENDHUNT] bot='{}' now kept phase={} wp={} script={}", botName,
					static_cast<int>(bot.huntPhase), bot.huntWaypointIdx + 1, bot.huntScriptId);
				return fmt::format("Bot '{}' is already {} (wp {}); nothing changed.", botName,
					bot.huntPhase == HuntPhase::LEAVING ? "LEAVING" : "RESUPPLYING", bot.huntWaypointIdx + 1);
			}
			bot.huntEndTime = OTSYS_TIME() - 1;
			bot.huntTargetId = 0;
			botlog::debug("[CMD_ENDHUNT] bot='{}' now from phase={} wp={} script={} -> LEAVING", botName,
				static_cast<int>(bot.huntPhase), bot.huntWaypointIdx + 1, bot.huntScriptId);
			beginHuntPhase(bot, HuntPhase::LEAVING);
			return fmt::format("Bot '{}' entered LEAVING now (party leader={} partyHuntId={}).", botName,
				bot.isPartyHuntLeader ? 1 : 0, bot.partyHuntId);
		}
		if (command == "endhunt") {
			if (bot.huntScriptId == 0) return fmt::format("Bot '{}' is not hunting.", botName);
			bot.huntEndTime = OTSYS_TIME() - 1;
			const HuntScript* ehScript = nullptr;
			for (const auto& s : huntScripts_) {
				if (s.id == bot.huntScriptId) { ehScript = &s; break; }
			}
			if (botScriptIsQuest(ehScript)) {
				return fmt::format("Bot '{}' huntEndTime forced to past — quest, so next tick transitions to LEAVING.", botName);
			}
			const size_t ehTotal = ehScript ? ehScript->patrolWaypoints.size() : 0;
			return fmt::format(
				"Bot '{}' marked ready to leave (huntEndTime forced to past). Ordinary hunt: transitions "
				"to LEAVING at the end of the current patrol lap — currently wp {}/{}.",
				botName, bot.huntWaypointIdx + 1, ehTotal);
		}

		// ---- lure: inspect, or force-arm, BOT_LURE_KITE for one bot ----
		// `lure`      — dump live lure + kite state
		// `lure <n>`  — session-only min_monsters override (0 disables for this bot)
		// `lure off`  — drop the override, back to whatever the script says
		// The override exists so a spawn can be tested without editing authored data;
		// it lives in a side map, so /cavebot reload clears it.
		if (command == "lure" || command.rfind("lure ", 0) == 0) {
			if (command.size() > 5) {
				const std::string arg = command.substr(5);
				if (arg == "off") {
					s_lureOverride.erase(bot.guid);
					clearLureRun(bot.guid);
					return fmt::format("Bot '{}': lure override cleared.", botName);
				}
				int n = -1;
				if (std::sscanf(arg.c_str(), "%d", &n) != 1 || n < 0 || n > 20) {
					return "usage: /cavebot <bot> lure [<0-20>|off]";
				}
				s_lureOverride[bot.guid] = static_cast<uint8_t>(n);
				clearLureRun(bot.guid); // re-arm against the new number on the next tick
				return fmt::format(
					"Bot '{}': lure override = {} (botLureEnable={}). {}",
					botName, n, lureCfg_.enable ? "true" : "false",
					n <= 1 ? "It attacks the first monster in range."
					       : "Arms on the next PATROLLING tick, level gate bypassed.");
			}
			const HuntScript* lScript = nullptr;
			for (const auto& sc : huntScripts_) {
				if (sc.id == bot.huntScriptId) { lScript = &sc; break; }
			}
			std::string out = fmt::format("[LURE] {} script={} enable={} want={}\n",
				botName, bot.huntScriptId, lureCfg_.enable ? "true" : "false",
				effectiveMinMonsters(bot, lScript));
			if (lScript) {
				out += fmt::format("  script min_monsters={} min_level={} category={} quest={}\n",
					lScript->minMonsters, lScript->levelMin, lScript->scriptCategory,
					lScript->isQuest ? 1 : 0);
			}
			auto lp = bot.getPlayer();
			out += fmt::format("  eligible={} level={} partyLeader={} override={}\n",
				lureEligible(bot, lScript, lp) ? "YES" : "no",
				lp ? lp->getLevel() : 0,
				(bot.isPartyHuntLeader && bot.partyHuntId > 0) ? "yes" : "no",
				s_lureOverride.count(bot.guid) ? std::to_string(s_lureOverride[bot.guid]) : "none");
			const auto lIt = s_lure.find(bot.guid);
			if (lIt == s_lure.end() || lIt->second.phase == LurePhase::Off) {
				out += "  state: not running\n";
			} else {
				const auto& r = lIt->second;
				out += fmt::format("  state: {} pack={} peak={} supportAggro={} elapsed={}s "
					"engagements={} lastTrigger={} hold={}\n",
					r.phase == LurePhase::Luring ? "LURING" : "ENGAGING",
					r.count, r.peak, r.supportAggro,
					r.startMs > 0 ? (OTSYS_TIME() - r.startMs) / 1000 : 0,
					r.engagements, r.lastTrigger,
					r.holdUntilMs > 0 ? "yes" : "no");
			}
			const auto kIt = s_kite.find(bot.guid);
			if (kIt == s_kite.end() || !kIt->second.active) {
				out += fmt::format("  kite: idle (enable={}{})\n",
					lureCfg_.kiteEnable ? "true" : "false",
					(kIt != s_kite.end() && kIt->second.cooldownUntilMs > OTSYS_TIME())
						? fmt::format(", cooldown {}ms", kIt->second.cooldownUntilMs - OTSYS_TIME())
						: "");
			} else {
				const auto& k = kIt->second;
				out += fmt::format("  kite: cursor={} window={}..{} dir={} legs={} elapsed={}s\n",
					k.cursor, k.minIdx, k.anchorIdx, static_cast<int>(k.dir), k.legs,
					k.startMs > 0 ? (OTSYS_TIME() - k.startMs) / 1000 : 0);
			}
			return out;
		}

		// ---- stop: Halt everything ----
		// ---- huntabort <scriptId> [n]: #97 test verb. Starts hunt <scriptId> and aborts it with a
		// COUNTED reason, n times (default 1), each from the tile the bot stands on now: the bot is
		// put back on that tile before every round, so the rounds are "the same tile" exactly and
		// the scenario does not race the bot's walking. Whatever the abort's recovery route set
		// up is released between rounds (same teardown as `stop`). The breaker's own reset (temple
		// teleport) on the 5th consecutive abort is left in place.
		if (command.rfind("huntabort", 0) == 0) {
			auto player = bot.getPlayer();
			if (!player) return fmt::format("Bot '{}' is not awake.", botName);
			std::istringstream in(command.substr(9));
			uint32_t sid = 0, rounds = 1;
			in >> sid >> rounds;
			const HuntScript* script = nullptr;
			for (const auto& s : huntScripts_) {
				if (s.id == sid) { script = &s; break; }
			}
			if (!script || script->isQuest) return fmt::format("Usage: huntabort <hunt scriptId> [rounds] (script {} not found or a quest)", sid);
			if (bot.huntScriptId != 0) return fmt::format("Bot '{}' is hunting {}; stop it first.", botName, bot.huntScriptId);
			const Position origin = player->getPosition();
			std::string streaks;
			for (uint32_t r = 0; r < rounds && r < 20; r++) {
				if (player->getPosition() != origin) {
					BOT_TELEPORT(player, origin, true);
					bot.currentPos = origin;
				}
				activeHunts_[script->id] = bot.guid;
				if (!script->spawnGroup.empty()) activeSpawnGroups_[script->spawnGroup] = bot.guid;
				bot.huntScriptId = script->id;
				bot.huntTownId = script->townId;
				bot.huntStartTime = OTSYS_TIME();
				bot.huntPhase = HuntPhase::PREPARING;
				bot.state = BotAIState::HUNTING;
				const bool hadStreak = s_huntAbortLoop.count(bot.guid) > 0;
				abortHunt(bot, "forced abort");
				auto it = s_huntAbortLoop.find(bot.guid);
				const uint32_t streak = it == s_huntAbortLoop.end() ? 0 : it->second.count;
				streaks += fmt::format(" {}", streak == 0 && hadStreak ? std::string("RESET") : std::to_string(streak));
				if (bot.huntScriptId != 0) { // recovery route re-reserved a script: release it
					activeHunts_.erase(bot.huntScriptId);
					for (auto& s : huntScripts_) {
						if (s.id == bot.huntScriptId && !s.spawnGroup.empty()) { activeSpawnGroups_.erase(s.spawnGroup); break; }
					}
					bot.huntScriptId = 0;
				}
				bot.recoveryWaypoints.clear();
				bot.isRecoveryRoute = false;
				bot.followingCityRoute = false;
				bot.cityRouteWps.clear();
				bot.cityRouteIdx = 0;
				bot.hasWalkTarget = false;
				bot.state = BotAIState::IDLE;
			}
			bot.stopCooldownUntil = OTSYS_TIME() + 300000; // stand still like `stop`
			const Position now = player->getPosition();
			return fmt::format("huntabort {} x{} for '{}': streak after each round:{} | origin=({},{},{}) now=({},{},{})",
				sid, rounds, botName, streaks, origin.x, origin.y, origin.z, now.x, now.y, now.z);
		}
		if (command == "stop") {
			// #391: `stop` abandons the walk like `teleport` / `goto` / `pin` (#211), also when the bot has
			// no hunt and so is not sent to the temple (that jump drops the walk itself, botEngineTeleport).
			commandResetWalk(bot, player);
			// #318: `stop` clears the journey below, so the guid-keyed Roshamuul trip and second leg go too
			// (they survived it and closed later as result=replaced).
			if (s_roshTrip.count(bot.guid)) {
				closeRoshamuulTrip(bot, "cancelled", "live");
			}
			s_travelThenDest.erase(bot.guid);
			s_shrineCross.erase(bot.guid);
			if (bot.huntScriptId > 0) {
				// Release hunt reservation directly — don't use abortHunt which tries recovery routes
				// and can re-reserve the script via findNearestRecoveryRoute
				s_leavingPhaseStart.erase(bot.guid);
				s_leavingWpTimer.erase(bot.guid);
				s_huntTravelStart.erase(bot.guid);
				activeHunts_.erase(bot.huntScriptId);
				for (auto& s : huntScripts_) {
					if (s.id == bot.huntScriptId && !s.spawnGroup.empty()) {
						activeSpawnGroups_.erase(s.spawnGroup);
						break;
					}
				}
				if (bot.isPartyHuntLeader && bot.partyHuntId > 0) {
					dissolvePartyHunt(bot.partyHuntId, "stop_command");
				}
				castLogError(bot, fmt::format("HUNT STOP: script={} kills={}", bot.huntScriptId, bot.huntKillCount));
				trackNavEvent("hunt_abort", bot, bot.huntScriptId, getHuntScriptName(bot, huntScripts_),
					bot.townId, "hunt", fmt::format("reason=stop command kills={}", bot.huntKillCount));
				teleportToTemple(bot, /*rescue=*/false);
				bot.huntScriptId = 0;
				bot.huntKillCount = 0;
				bot.huntIgnoredMonsters.clear();
				bot.recoveryWaypoints.clear();
				bot.isRecoveryRoute = false;
			}
			bot.state = bot.active ? BotAIState::IDLE : BotAIState::INACTIVE;
			bot.hasWalkTarget = false;
			bot.currentPOI = nullptr;
			// `stop` abandons the current walk AND any active fishing session, so release both
			// claims with it. clearFishingRun is a superset of clearPlannerWalk; the narrower call
			// left a session orphaned here, because only doDwelling ticks one and `stop` forces
			// IDLE.
			clearFishingRun(bot.guid);
			endHouseVisit(bot.guid, "stop"); // same reasoning: only doDwelling ticks a visit
			endShrineVisit(bot.guid, "stop");
			bot.hasDepotTarget = false;
			bot.returningHome = false;
			bot.attackerId = 0;
			bot.pkTarget = 0;
			bot.ignoredAttackerId = 0;
			bot.ignoredHitBack = false;
			bot.combatDecision.clear();
			bot.combatStartTime = 0;
			bot.lastCombatProgress = 0;
			bot.pvpManaSpent = 0;
			bot.huntTargetId = 0;
			bot.travelDestTownId = 0;
			bot.travelPhase.clear();
			bot.pendingHuntAfterTravel = false;
			bot.travelDestVerified = false;
			bot.triedRouteSources.clear();
			bot.lastRouteDestination.clear();
			bot.followingCityRoute = false;
			bot.cityRouteWps.clear();
			bot.cityRouteIdx = 0;
			bot.pathFailCount = 0;
			bot.stopCooldownUntil = OTSYS_TIME() + 300000; // 5 min cooldown — no auto hunt/travel
			resetFloorChange(bot);
			// Adventurer's Stone trip cleanup
			if (bot.advStoneActive) {
				castLog(bot, "STOP: aborting Adventurer's Stone trip");
				endAdventurerStoneTrip(bot);
			}
			// Clear engine-level targets so the player stops auto-attacking and following
			player->setAttackedCreature(nullptr);
			player->setFollowCreature(nullptr);
			player->stopWalk();
			return fmt::format("Bot '{}' stopped (5 min cooldown, use 'resume' to cancel).", botName);
		}

		// ---- advstone [chest|dummy [<weaponId>]|waypoint]: Manually start an Adv Stone trip ----
		// Bot must be standing in a temple PZ. Optional sub-arg forces the dwell mode for
		// this trip (one-shot; resets after consumption). For dummy, an optional 2nd arg
		// forces a specific Lasting Exercise weapon id (e.g. 35290 for wand, 35288 for bow).
		// Without args, mode and weapon are randomly rolled per production behavior.
		//   advstone                 -> random mode
		//   advstone chest           -> force chest dwell
		//   advstone dummy           -> force dummy, random weapon
		//   advstone dummy 35290     -> force dummy with wand
		//   advstone waypoint        -> force route waypoint dwell
		if (command == "advstone" || command.rfind("advstone ", 0) == 0) {
			if (!bot.active) return fmt::format("Bot '{}' is not active.", botName);
			if (bot.advStoneActive) return fmt::format("Bot '{}' is already on a trip.", botName);
			// Parse optional mode arg + optional weapon id (for dummy mode only).
			std::string modeArg;
			std::string weaponArg;
			if (command.size() > 9) {
				std::string rest = command.substr(9);
				auto sp = rest.find(' ');
				if (sp == std::string::npos) {
					modeArg = rest;
				} else {
					modeArg = rest.substr(0, sp);
					weaponArg = rest.substr(sp + 1);
				}
			}
			if (!modeArg.empty()) {
				if (modeArg == "chest") s_forceAdvStoneNextMode = 1;
				else if (modeArg == "dummy") s_forceAdvStoneNextMode = 2;
				else if (modeArg == "waypoint" || modeArg == "wp") s_forceAdvStoneNextMode = 3;
				else return fmt::format("Unknown advstone mode '{}'. Valid: chest, dummy, waypoint.", modeArg);
			}
			if (!weaponArg.empty()) {
				if (s_forceAdvStoneNextMode != 2) {
					return fmt::format("advstone: weapon id arg '{}' only valid with mode 'dummy'.", weaponArg);
				}
				try {
					int parsed = std::stoi(weaponArg);
					if (parsed <= 0 || parsed > 65535) {
						return fmt::format("advstone: invalid weapon id '{}'.", weaponArg);
					}
					s_forceAdvStoneNextWeapon = static_cast<uint16_t>(parsed);
				} catch (...) {
					return fmt::format("advstone: weapon id '{}' is not a number.", weaponArg);
				}
			}
			if (startAdventurerStoneTrip(bot)) {
				return fmt::format("Bot '{}' Adventurer's Stone trip started from town {}{}{}.",
					botName, bot.advStoneStartTownId,
					modeArg.empty() ? "" : fmt::format(" (forced mode={})", modeArg),
					weaponArg.empty() ? "" : fmt::format(" (forced weapon={})", weaponArg));
			}
			s_forceAdvStoneNextMode = 0;   // clear on failure
			s_forceAdvStoneNextWeapon = 0; // clear on failure
			return fmt::format("Bot '{}' failed to start trip (not in temple PZ, pz-locked, or route not loaded).", botName);
		}

		// ---- resume: Resume normal AI from IDLE ----
		// ---- pin: hold a bot still for observation (debug mode) ----
		// A pinned bot never self-assigns work (doActivityReroll returns early) and hibernateBot
		// refuses it on every path but a by-name `hibernate` (#276), so it stays awake and idle
		// until told to do something. A hunt it is told to do keeps its script across resupply.
		// This is what makes `reload debug,<names>` usable: without it the bot picks a hunt
		// mid-observation and a manual `goto` gets silently overwritten. Unlike `stop`, it
		// does not expire.
		// ---- PERF STRESS HARNESS: per-bot probe control ----
		//
		// `probe on` marks this bot as if a human were cast-watching it, which is what makes the
		// whole harness work without a client: getCastViewerCount() folds the synthetic count in,
		// so the hibernation guard, both anchor lists (C++ and bot_hibernation.lua), botWalkObserved,
		// the roam watched test and the chat observer gate all treat it as a camera.
		//
		// It also PINS the bot. Without that the probe self-assigns hunts, boards boats and
		// teleports to patrol starts, so it wanders off the itinerary mid-window and silently moves
		// the anchor the measurement depends on. (findBotsForParty and onBotInvited now honour pin
		// too, so a probe can no longer be conscripted into somebody else's party either.)
		// `probe watch on|off` -- observe a bot WITHOUT pinning it.
		//
		// The itinerary probe (`probe on`) is pinned so it stays where the scenario put it. A
		// hunt watch is the opposite case: the bot is already doing the expensive thing, and the
		// only missing ingredient is a camera. Pinning it would clear its hunt script and walk
		// target -- destroying the very workload being measured.
		//
		// This is what makes observed HUNTING measurable unattended: ask whohunts which bots hold
		// a hunt reservation, watch those, and the observer IS the hunter. No spawn coordination,
		// no probe parked in a spawn hoping something happens, and no probe-death problem.
		// Watching a hibernated hunter also materialises its virtual hunt into a real one, which
		// is exactly the expensive path a player walking into a spawn would trigger.
		if (command == "probe watch on" || command == "probe watch off") {
			if (command == "probe watch off") {
				s_probeBots.erase(bot.guid);
				if (auto pl = bot.getPlayer()) { pl->setSyntheticCastViewers(0); }
				return fmt::format("Bot '{}' probe-watch OFF.", botName);
			}
			if (!player) {
				return fmt::format("Bot '{}' has no Player -- cannot watch.", botName);
			}
			s_probeBots.insert(bot.guid);
			player->setSyntheticCastViewers(1);
			return fmt::format("Bot '{}' probe-watch ON (unpinned) hunt={} phase={} at ({},{},{}).",
				botName, bot.huntScriptId, static_cast<int>(bot.huntPhase),
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		}

		if (command == "probe on" || command == "probe off" || command == "probe status") {
			if (command == "probe status") {
				return fmt::format("Bot '{}' probe={} pinned={} syntheticViewers={}",
					botName, s_probeBots.count(bot.guid) ? "yes" : "no",
					s_debugPinned.count(bot.guid) ? "yes" : "no",
					player ? player->getCastViewerCount() : 0);
			}
			if (command == "probe off") {
				s_probeBots.erase(bot.guid);
				s_debugPinned.erase(bot.guid);
				debugIsolateAfterUnpin(bot.guid, "probe off");
				if (player) { player->setSyntheticCastViewers(0); }
				return fmt::format("Bot '{}' probe OFF (unpinned).", botName);
			}
			// probe on. A hibernated bot has no live Player in the online map, so wake it first --
			// otherwise the flag would land on nothing and the probe would be silently inert.
			bool pinnedForWake = false;
			if (bot.hibernated) {
				// Pin before the wake: see the hibernated branch above.
				pinnedForWake = s_debugPinned.insert(bot.guid).second;
				wakeBot(bot.guid);
				player = bot.getPlayer();
			}
			if (!player) {
				if (pinnedForWake) {
					s_debugPinned.erase(bot.guid);
					debugIsolateAfterUnpin(bot.guid, "probe on wake failed");
				}
				return fmt::format("Bot '{}' has no Player — cannot arm as probe.", botName);
			}
			s_probeBots.insert(bot.guid);
			// Same teardown `pin on` performs: drop whatever work it had picked up.
			s_debugPinned.insert(bot.guid);
			bot.stopCooldownUntil = 0;
			bot.huntScriptId = 0;
			bot.hasWalkTarget = false;
			bot.currentPOI = nullptr;
			bot.state = bot.active ? BotAIState::IDLE : BotAIState::INACTIVE;
			player->setSyntheticCastViewers(1);
			return fmt::format("Bot '{}' probe ON (pinned, observed) at ({},{},{}).",
				botName, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		}

		// `probe teleport x,y,z` — move the probe AND fire the wake burst a real player's teleport
		// would fire. Game::internalTeleport deliberately gates that burst on !isBotPlayer(), and
		// that guard is left alone: relaxing it would make EVERY autonomous bot teleport (hunt
		// teleport-to-start, teleport home, roam home, boat travel, party assembly) fire a 100-tile
		// burst at an uncontrolled position, and would re-enter wakeBotsInRadius, whose burst
		// accumulator is explicitly not re-entrant. Firing it here instead keeps bursts to exactly
		// the ones the harness asked for.
		if (command.rfind("probe teleport ", 0) == 0) {
			if (!s_probeBots.count(bot.guid)) {
				return fmt::format("Bot '{}' is not a probe — run `probe on` first.", botName);
			}
			int x = 0, y = 0, z = 0;
			if (std::sscanf(command.c_str() + 15, "%d,%d,%d", &x, &y, &z) != 3) {
				return "Invalid format. Use: probe teleport x,y,z";
			}
			const Position dest(static_cast<uint16_t>(x), static_cast<uint16_t>(y),
				static_cast<uint8_t>(z));
			commandResetWalk(bot, player); // #211: same dead-queue hazard as `teleport`
			BOT_TELEPORT(player, dest, true);
			bot.currentPos = dest;
			bot.lastPos = dest;
			if (uint32_t newTownId = findNearestTown(dest); newTownId > 0) {
				bot.townId = newTownId;
				auto town = g_game().map.towns.getTown(newTownId);
				bot.townName = town ? town->getName() : fmt::format("town {}", newTownId);
			}
			const uint32_t woke = wakeBotsInRadius(dest, 100);
			return fmt::format("Bot '{}' probe-teleported to ({},{},{}) town={} woke={}",
				botName, x, y, z, bot.townName, woke);
		}

		if (command == "pin on" || command == "pin off" || command == "pin status") {
			if (command == "pin on") {
				commandResetWalk(bot, player, /*dropCombat=*/true); // #211: a pinned bot starts clean
				// #276: release the hunt it held. Zeroing huntScriptId alone (below) leaked the
				// reservation, so nobody else could hunt that spawn until the next reload.
				commandEndHuntInPlace(bot, "pin");
				s_debugPinned.insert(bot.guid);
				bot.stopCooldownUntil = 0; // pin supersedes the 5-min stop cooldown
				bot.huntScriptId = 0;
				bot.hasWalkTarget = false;
				bot.currentPOI = nullptr;
				bot.state = bot.active ? BotAIState::IDLE : BotAIState::INACTIVE;
				botlog::debug("[PIN] on bot='{}' guid={} pos=({},{},{})", botName, bot.guid,
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
				return fmt::format("Bot '{}' PINNED — no auto tasks, no hibernation (only `hibernate` by name); "
					"a hunt you give it keeps its script across resupply.", botName);
			}
			if (command == "pin off") {
				s_debugPinned.erase(bot.guid);
				debugIsolateAfterUnpin(bot.guid, "pin off");
				// #377 item 1: `pin on` ended an island trip in place; a bot still on the island without a trip
				// is the orphan activateBot sends home at a restart (findNearestTown reads the island as no
				// town, so the normal AI would never walk it off). Same exit, start town = its DB home town.
				if (!bot.advStoneActive && player && isOnAdvStoneIsland(player->getPosition())) {
					auto home = player->getTown();
					bot.advStoneStartTownId = home ? home->getID() : bot.townId;
					endAdventurerStoneTripAtHome(bot, player, "unpin_orphan");
				}
				const auto skipIt = s_pinHibSkips.find(bot.guid);
				botlog::debug("[PIN] off bot='{}' guid={} hibSkips={}", botName, bot.guid,
					skipIt == s_pinHibSkips.end() ? 0 : skipIt->second.count);
				s_pinHibSkips.erase(bot.guid);
				return fmt::format("Bot '{}' unpinned — normal AI resumes (hibernation included).", botName);
			}
			const auto skipIt = s_pinHibSkips.find(bot.guid);
			return fmt::format("Bot '{}' pinned={} (total pinned={}) hibSkips={} hibSkipsTotal={}",
				botName, s_debugPinned.count(bot.guid) ? "yes" : "no", s_debugPinned.size(),
				skipIt == s_pinHibSkips.end() ? 0 : skipIt->second.count, s_pinHibSkipsTotal);
		}

		if (command == "resume") {
			if (!bot.active) return fmt::format("Bot '{}' is not active.", botName);
			bot.state = BotAIState::IDLE;
			bot.hasWalkTarget = false;
			bot.currentPOI = nullptr;
			bot.stopCooldownUntil = 0; // Clear stop cooldown
			return fmt::format("Bot '{}' resumed (IDLE).", botName);
		}

		// ---- active: Force-activate an inactive bot (teleport to temple) ----
		if (command == "active") {
			if (bot.active) return fmt::format("Bot '{}' is already active.", botName);
			if (activateBot(bot.guid)) {
				return fmt::format("Bot '{}' activated.", botName);
			}
			return fmt::format("Bot '{}' failed to activate.", botName);
		}

		// ---- active x,y,z: Teleport to position, activate, enable cast ----
		if (command.size() >= 6 && command.substr(0, 7) == "active ") {
			auto args = command.substr(7);
			int x = 0, y = 0, z = 0;
			if (sscanf(args.c_str(), "%d,%d,%d", &x, &y, &z) == 3 && x > 0 && y > 0 && z >= 0) {
				Position targetPos(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
				// If already active, just teleport
				if (bot.active) {
					BOT_TELEPORT(player, targetPos, true);
					bot.currentPos = targetPos;
					syncTownIdToPos(bot);
					return fmt::format("Bot '{}' teleported to ({},{},{}).", botName, x, y, z);
				}
				// Activate: set state, teleport to admin position, restore HP, enable cast
				bot.active = true;
				bot.state = BotAIState::IDLE;
				bot.tickCounter = botInitialTickPhase(bot.guid);  // guid-phased (Phase 1) — not 0

				BOT_TELEPORT(player, targetPos, true);
				bot.currentPos = targetPos;
				syncTownIdToPos(bot);

				player->health = player->healthMax;
				player->mana = player->getMaxMana();
				g_game().addCreatureHealth(player);
				g_game().addPlayerMana(player);

				player->setFightMode(FIGHTMODE_ATTACK);
				// Same switch as activate/wake/reload (#131 review); also moves the cast_broadcasters
				// write off the dispatcher (it was a synchronous executeQuery here).
				enableBotCastBroadcast(bot.guid, player);

				botlog::debug("[BotEngine] Activated bot '{}' at ({},{},{}) via admin command",
					player->getName(), x, y, z);
				return fmt::format("Bot '{}' activated at ({},{},{}) with cast ON.", botName, x, y, z);
			}
			return fmt::format("Usage: active x,y,z — got '{}'", args);
		}

		// ---- inactive: Force-deactivate bot (true offline — removed from world) ----
		if (command == "inactive") {
			if (!bot.active) {
				return fmt::format("Bot '{}' already inactive.", botName);
			}
			forceDeactivateBot(bot.guid);
			return fmt::format("Bot '{}' deactivated — removed from world.", botName);
		}

		// ---- verbose on/off (also: log on/off) ----
		if (command == "verbose on" || command == "log on") {
			bot.verboseLog = true;
			bot.verboseLogManual = true;
			return fmt::format("Bot '{}' verbose logging enabled (manual).", botName);
		}
		if (command == "verbose off" || command == "log off") {
			bot.verboseLog = false;
			bot.verboseLogManual = false;
			return fmt::format("Bot '{}' verbose logging disabled.", botName);
		}

		// ---- debug_kills <N>: Set per-bot hunt kill limit (0 = time-based only) ----
		if (command.size() > 12 && command.substr(0, 12) == "debug_kills ") {
			uint32_t limit = 0;
			try { limit = std::stoul(command.substr(12)); } catch (...) {}
			bot.huntDebugKillLimit = limit;
			if (limit == 0) {
				return fmt::format("Bot '{}' hunt mode: time-based (30-180 min, no kill limit).", botName);
			}
			return fmt::format("Bot '{}' debug hunt kill limit set to {}.", botName, limit);
		}

		// ---- hunt [name|id]: Start a hunt ----
		if (command == "hunt" || (command.size() > 5 && command.substr(0, 5) == "hunt ")) {
			if (!bot.active) return fmt::format("Bot '{}' is not active.", botName);
			if (bot.huntScriptId > 0) {
				std::string scriptName;
				for (const auto& s : huntScripts_) {
					if (s.id == bot.huntScriptId) { scriptName = s.name; break; }
				}
				return fmt::format("Bot '{}' already hunting '{}' (script={}).", botName, scriptName, bot.huntScriptId);
			}

			if (command == "hunt") {
				// No args - pick random eligible
				if (tryStartHunt(bot)) {
					std::string scriptName;
					for (const auto& s : huntScripts_) {
						if (s.id == bot.huntScriptId) { scriptName = s.name; break; }
					}
					return fmt::format("Bot '{}' started hunt '{}' (script={}).", botName, scriptName, bot.huntScriptId);
				}
				return fmt::format("Bot '{}' no eligible hunts found.", botName);
			}

			// Hunt with name/ID filter
			auto args = command.substr(5);
			uint32_t scriptId = 0;
			try { scriptId = std::stoul(args); } catch (...) {}

			if (scriptId == 0) {
				// Search by name substring (case-insensitive)
				std::string argsLower = args;
				std::transform(argsLower.begin(), argsLower.end(), argsLower.begin(), ::tolower);
				// Find best (shortest name) match for specificity
				size_t bestLen = std::string::npos;
				for (const auto& script : huntScripts_) {
					std::string nameLower = script.name;
					std::transform(nameLower.begin(), nameLower.end(), nameLower.begin(), ::tolower);
					if (nameLower.find(argsLower) != std::string::npos) {
						if (script.name.size() < bestLen) {
							bestLen = script.name.size();
							scriptId = script.id;
						}
					}
				}
			}

			if (scriptId == 0) {
				return fmt::format("Hunt not found: '{}'", args);
			}

			// Find the script and check eligibility
			const HuntScript* target = nullptr;
			for (const auto& s : huntScripts_) {
				if (s.id == scriptId) { target = &s; break; }
			}
			if (!target) return fmt::format("Hunt script {} not found.", scriptId);
			if (!target->enabled) return fmt::format("Hunt '{}' is disabled.", target->name);
			if (target->patrolWaypoints.empty() && target->scriptCategory != "traveling") return fmt::format("Hunt '{}' has no patrol waypoints.", target->name);
			// If another bot has this hunt reserved, stop them and free the reservation
			if (activeHunts_.count(scriptId)) {
				uint32_t existingGuid = activeHunts_[scriptId];
				if (existingGuid != bot.guid) {
					auto existIt = guidToIndex_.find(existingGuid);
					if (existIt != guidToIndex_.end()) {
						auto& existBot = bots_[existIt->second];
						s_leavingPhaseStart.erase(existBot.guid);
						s_leavingWpTimer.erase(existBot.guid);
						s_huntTravelStart.erase(existBot.guid);
						if (existBot.isPartyHuntLeader && existBot.partyHuntId > 0) {
							dissolvePartyHunt(existBot.partyHuntId, "hunt_reassign");
						}
						castLogError(existBot, fmt::format("HUNT EVICTED: script={} kills={} (reassigned to {})",
							existBot.huntScriptId, existBot.huntKillCount, botName));
						trackNavEvent("hunt_abort", existBot, existBot.huntScriptId, getHuntScriptName(existBot, huntScripts_),
							existBot.townId, "hunt", fmt::format("reason=evicted for {} kills={}", botName, existBot.huntKillCount));
						teleportToTemple(existBot, /*rescue=*/false);
						existBot.huntScriptId = 0;
						existBot.huntKillCount = 0;
						existBot.huntIgnoredMonsters.clear();
						existBot.recoveryWaypoints.clear();
						existBot.isRecoveryRoute = false;
						existBot.state = existBot.active ? BotAIState::IDLE : BotAIState::INACTIVE;
						existBot.hasWalkTarget = false;
						existBot.currentPOI = nullptr;
					}
					activeHunts_.erase(scriptId);
				}
			}
			if (!target->spawnGroup.empty() && activeSpawnGroups_.count(target->spawnGroup)) {
				uint32_t existingGuid = activeSpawnGroups_[target->spawnGroup];
				if (existingGuid != bot.guid) {
					auto existIt = guidToIndex_.find(existingGuid);
					if (existIt != guidToIndex_.end()) {
						auto& existBot = bots_[existIt->second];
						s_leavingPhaseStart.erase(existBot.guid);
						s_leavingWpTimer.erase(existBot.guid);
						s_huntTravelStart.erase(existBot.guid);
						if (existBot.isPartyHuntLeader && existBot.partyHuntId > 0) {
							dissolvePartyHunt(existBot.partyHuntId, "hunt_reassign");
						}
						castLogError(existBot, fmt::format("HUNT EVICTED: script={} kills={} (spawnGroup reassigned to {})",
							existBot.huntScriptId, existBot.huntKillCount, botName));
						trackNavEvent("hunt_abort", existBot, existBot.huntScriptId, getHuntScriptName(existBot, huntScripts_),
							existBot.townId, "hunt", fmt::format("reason=spawnGroup evicted for {} kills={}", botName, existBot.huntKillCount));
						teleportToTemple(existBot, /*rescue=*/false);
						existBot.huntScriptId = 0;
						existBot.huntKillCount = 0;
						existBot.huntIgnoredMonsters.clear();
						existBot.recoveryWaypoints.clear();
						existBot.isRecoveryRoute = false;
						existBot.state = existBot.active ? BotAIState::IDLE : BotAIState::INACTIVE;
						existBot.hasWalkTarget = false;
						existBot.currentPOI = nullptr;
					}
					activeSpawnGroups_.erase(target->spawnGroup);
				}
			}

			// Admin forced hunt — skip level/vocation checks (only auto-hunt uses filters)

			// Reserve and start. Quests take no reservation — they are shared under a
			// cooldown, and a stray activeHunts_ entry here would be invisible to the
			// auto-picker (which no longer consults it for quests) while still blocking
			// recovery searches.
			const bool targetIsQuest = target->isQuest || target->scriptCategory == "quest";
			if (targetIsQuest) {
				botStampQuestStart(target->id);
			} else {
				activeHunts_[target->id] = bot.guid;
				if (!target->spawnGroup.empty()) {
					activeSpawnGroups_[target->spawnGroup] = bot.guid;
				}
			}

			bot.huntScriptId = target->id;
			logHuntAssign(bot, target->id);
			bot.huntTownId = target->townId;
			bot.huntStartTime = OTSYS_TIME();
			bot.huntEndTime = targetIsQuest
				? botQuestHuntEndTime(bot.huntStartTime)
				: bot.huntStartTime + uniform_random(g_configManager().getNumber(BOT_HUNT_TIME_MIN_SEC), g_configManager().getNumber(BOT_HUNT_TIME_MAX_SEC)) * 1000LL;
			bot.huntKillCount = 0;
			bot.huntWaypointIdx = 0;
			bot.huntPatrolCycles = 0;
			bot.huntTargetId = 0;
			bot.huntChaseFailCount = 0;
			bot.huntIgnoredMonsters.clear();
			bot.huntWaypointSkipCount = 0;

			if (target->townId != bot.townId) {
				bot.pendingHuntAfterTravel = true;
				startTravel(bot, target->townId);
				return fmt::format("Bot '{}' hunting '{}' — traveling to town {} first.", botName, target->name, target->townId);
			}

			if (target->scriptCategory == "traveling") {
				castLog(bot, fmt::format("CITY WALK START: '{}'", target->name));
				beginHuntPhase(bot, HuntPhase::TRAVEL_TO);
				return fmt::format("Bot '{}' started city walk '{}' (script={}).", botName, target->name, target->id);
			}
			beginHuntPhase(bot, HuntPhase::PREPARING);
			return fmt::format("Bot '{}' started hunt '{}' (script={}, town={}).", botName, target->name, target->id, target->townId);
		}

		// ---- invitebot <otherBot>: send a REAL party invite from this bot to another bot ----
		// The click-invite path needs a game client, which no headless test can drive. This issues
		// the identical call the client does (Game::playerInviteToParty -> Party::invitePlayer), so
		// the acceptance machine cannot tell the two apart — everything mechanical about
		// click-invite is covered by this command. Only the UX/feel needs a human.
		if (command.size() > 10 && command.substr(0, 10) == "invitebot ") {
			std::string otherName = command.substr(10);
			// `invitebot <name> now` (test harness, ult_aoe_gate e): join at once, skipping the
			// human-like accept flow, which pinned bots decline by design.
			bool joinNow = false;
			if (otherName.size() > 4 && otherName.substr(otherName.size() - 4) == " now") {
				joinNow = true;
				otherName.resize(otherName.size() - 4);
			}
			// Same exact-name linear scan the rest of this handler uses — there is no name index.
			BotState* otherPtr = nullptr;
			for (auto& b : bots_) {
				if (b.name == otherName) { otherPtr = &b; break; }
			}
			if (!otherPtr) return fmt::format("Bot '{}' not found.", otherName);
			auto& otherBot = *otherPtr;
			if (!bot.active) return fmt::format("Inviter bot '{}' is not active.", botName);
			if (!otherBot.active || otherBot.hibernated) {
				return fmt::format("Target bot '{}' must be awake (active={} hibernated={}). "
					"Wake it first.", otherBot.name, otherBot.active, otherBot.hibernated);
			}
			auto inviterPlayer = bot.getPlayer();
			auto inviteePlayer = otherBot.getPlayer();
			if (!inviterPlayer || !inviteePlayer) return "Both bots need a live Player.";
			if (inviteePlayer->getParty()) {
				return fmt::format("'{}' is already in a party.", otherBot.name);
			}
			// Never reuse a party we do not lead (the BOT_PARTY_LEAK_FIX invariant).
			if (auto stale = inviterPlayer->getParty(); stale && stale->getLeader() != inviterPlayer) {
				reclaimStaleCanaryParty(bot.guid, "invitebot");
			}
			auto party = inviterPlayer->getParty();
			if (!party) party = Party::create(inviterPlayer);
			if (!party) return "Failed to create the test party.";
			if (!party->invitePlayer(inviteePlayer)) {
				return fmt::format("invitePlayer refused for '{}'.", otherBot.name);
			}
			// An all-bot party has no real player to shield it from sweepStaleCanaryParties, so
			// exempt both ends for 15 minutes or the sweep would reclaim the test mid-run.
			const int64_t ttl = OTSYS_TIME() + 15 * 60 * 1000;
			s_inviteDebugKeepAlive[bot.guid] = ttl;
			s_inviteDebugKeepAlive[otherBot.guid] = ttl;
			if (joinNow) {
				if (!party->joinParty(inviteePlayer) || !inviterPlayer->isPartner(inviteePlayer)) {
					return fmt::format("joinParty refused for '{}'.", otherBot.name);
				}
				botlog::debug("[BotEngine] [PINVITE] invitebot-now: '{}' joined '{}' (bot-only party)",
					otherBot.name, bot.name);
				return fmt::format("'{}' joined '{}' (bot-only party).", otherBot.name, bot.name);
			}
			botlog::debug("[BotEngine] [PINVITE] invitebot: '{}' invited '{}' (real Party::invitePlayer)",
				bot.name, otherBot.name);
			return fmt::format("'{}' invited '{}'. Watch [PINVITE]; inviteEnable={}.",
				bot.name, otherBot.name, inviteCfg_.enable ? "true" : "false");
		}

		// ---- partytest <vocList> [min,max] [teleport]: drive the PRODUCTION /party formation
		// headlessly with this bot standing in for the human leader. Same code path the player
		// command uses, minus the real-player requirement — which is exactly the path that read
		// past an empty openTiles vector and segfaulted the server, so it needs a test that does
		// not require a client. ----
		if (command.size() > 10 && command.substr(0, 10) == "partytest ") {
			if (!bot.active || bot.hibernated) {
				return fmt::format("Bot '{}' must be awake to stand in as leader.", botName);
			}
			auto leaderP = bot.getPlayer();
			if (!leaderP) return fmt::format("Bot '{}' has no live Player.", botName);
			s_inviteDebugKeepAlive[bot.guid] = OTSYS_TIME() + 15 * 60 * 1000;
			return executeCommand("*", fmt::format("party createbot {} {}",
				leaderP->getID(), command.substr(10)));
		}

		// ---- disbandparty: tear down this bot's party and release its members ----
		if (command == "disbandparty") {
			auto leaderPlayer = bot.getPlayer();
			if (!leaderPlayer) return fmt::format("Bot '{}' has no live Player.", botName);
			auto party = leaderPlayer->getParty();
			if (!party) return fmt::format("Bot '{}' is not in a party.", botName);
			// exitPartyMode each bot member first so engine state and Canary state come down
			// together — and so the exit-in-place semantics are what the test observes.
			std::vector<uint32_t> memberGuids;
			for (const auto& m : party->getMembers()) {
				if (m && m->isBotPlayer()) memberGuids.push_back(m->getGUID());
			}
			for (uint32_t g : memberGuids) {
				if (auto it = guidToIndex_.find(g); it != guidToIndex_.end()) {
					exitPartyMode(bots_[it->second]);
				}
			}
			dropAssemblyMember(bot.guid, "disbandparty");
			s_inviteDebugKeepAlive.erase(bot.guid);
			for (uint32_t g : memberGuids) s_inviteDebugKeepAlive.erase(g);
			if (leaderPlayer->getParty()) party->disband();
			return fmt::format("Disbanded '{}' party ({} bot member(s) released in place).",
				botName, memberGuids.size());
		}

		// ---- partyhunt [script_id]: Force a bot to start a party hunt (ROUND2 E: ANY vocation —
		// the leader is elected EK > RP > initiator, so the named bot may end up a support) ----
		if (command == "partyhunt" || (command.size() > 10 && command.substr(0, 10) == "partyhunt ")) {
			if (!bot.active) return fmt::format("Bot '{}' is not active.", botName);
			if (bot.partyHuntId > 0) {
				return fmt::format("Bot '{}' already in party hunt #{} {}.", botName, bot.partyHuntId, partyHuntMemberNames(bot.partyHuntId, bot.guid));
			}
			int32_t forceScriptId = -1; // BOT_PARTY_CAP: see the hibernated handler above — -1 = admin, no script.
			if (command.size() > 10) {
				try { forceScriptId = std::stoi(command.substr(10)); } catch (...) {}
			}
			// For hibernated bots, skip this (tryStartPartyHunt clears the virtualSim hunt reservation
			// itself before waking). #490: the hunt ends in place, as for goto / teleport / pin. abortHunt
			// picked a recovery route (another script reserved, isRecoveryRoute set) that the party hunt
			// then inherited as its LEAVING route. [CMD_HUNT_END] via=partyhunt.
			if ((bot.huntScriptId > 0 || bot.isRecoveryRoute) && !bot.hibernated) {
				commandEndHuntInPlace(bot, "partyhunt");
			}
			botClearStaleRecovery(bot, "cmd_partyhunt");
			if (!bot.hibernated) {
				bot.state = BotAIState::IDLE;
				bot.hasWalkTarget = false;
				bot.stopCooldownUntil = 0;
			}
			if (tryStartPartyHunt(bot, forceScriptId)) {
				return fmt::format("Bot '{}' started party hunt #{} (script={}) {}.",
					botName, bot.partyHuntId, bot.huntScriptId, partyHuntMemberNames(bot.partyHuntId, bot.guid));
			}
			return fmt::format("Bot '{}' failed to start party hunt (no ED available or no eligible scripts).", botName);
		}

		// ---- travel <city name or id> [wp_number]: Inter-city travel (or teleport to route waypoint) ----
		if (command.size() > 7 && command.substr(0, 7) == "travel ") {
			if (!bot.active) return fmt::format("Bot '{}' is not active.", botName);
			auto args = command.substr(7);

			// Split off trailing number if present (e.g. "thais 5" → townStr="thais", wpNum=5)
			std::string townStr = args;
			int32_t wpNum = -1;
			auto lastSpace = args.rfind(' ');
			if (lastSpace != std::string::npos) {
				std::string maybeName = args.substr(0, lastSpace);
				std::string maybeNum = args.substr(lastSpace + 1);
				bool isNumber = !maybeNum.empty() && std::all_of(maybeNum.begin(), maybeNum.end(), ::isdigit);
				if (isNumber) {
					townStr = maybeName;
					wpNum = std::stoi(maybeNum);
				}
			}

			uint32_t destId = 0;
			// Try numeric ID first (only if no wp number was split off)
			if (wpNum < 0) {
				try { destId = std::stoul(townStr); } catch (...) {}
			}

			// Try town name (exact then partial, case-insensitive)
			if (destId == 0) {
				std::string argsLower = townStr;
				std::transform(argsLower.begin(), argsLower.end(), argsLower.begin(), ::tolower);

				// Pass 1: exact match
				for (const auto& [id, town] : g_game().map.towns.getTowns()) {
					if (id == 0) continue;
					std::string townLower = town->getName();
					std::transform(townLower.begin(), townLower.end(), townLower.begin(), ::tolower);
					if (townLower == argsLower) {
						destId = id;
						break;
					}
				}

				// Pass 2: partial/substring match (shortest name wins)
				if (destId == 0) {
					size_t bestLen = std::string::npos;
					for (const auto& [id, town] : g_game().map.towns.getTowns()) {
						if (id == 0) continue;
						std::string townLower = town->getName();
						std::transform(townLower.begin(), townLower.end(), townLower.begin(), ::tolower);
						if (townLower.find(argsLower) != std::string::npos && town->getName().size() < bestLen) {
							bestLen = town->getName().size();
							destId = id;
						}
					}
				}
			}

			if (destId == 0) return fmt::format("Town not found: '{}'", townStr);

			// If waypoint number provided, teleport to that waypoint in the route
			if (wpNum >= 0) {
				// Look up the depot→boat route in the bot's CURRENT town (walk_to_boat)
				const auto* toBoatRoute = findCityRoute(bot.townId, "depot", "boat");
				// Also look up the boat→depot route in the DESTINATION town (walk_from_boat)
				const auto* fromBoatRoute = findCityRoute(destId, "boat", "depot");

				// Try source town depot→boat first
				if (toBoatRoute && wpNum < static_cast<int32_t>(toBoatRoute->size())) {
					auto& wp = (*toBoatRoute)[wpNum];
					BOT_TELEPORT(player, wp.pos, true);
					bot.currentPos = wp.pos;
					return fmt::format("Bot '{}' teleported to wp {}/{} of {}|depot~boat ({},{},{}) type={}.",
						botName, wpNum, toBoatRoute->size(), bot.townName,
						wp.pos.x, wp.pos.y, wp.pos.z, waypointTypeName(wp.type));
				}

				// If wpNum exceeds source route, try destination boat→depot
				if (fromBoatRoute) {
					// Offset: subtract source route size to index into dest route
					int32_t destIdx = toBoatRoute ? wpNum - static_cast<int32_t>(toBoatRoute->size()) : wpNum;
					if (destIdx >= 0 && destIdx < static_cast<int32_t>(fromBoatRoute->size())) {
						auto destTown = g_game().map.towns.getTown(destId);
						std::string destName = destTown ? destTown->getName() : "?";
						auto& wp = (*fromBoatRoute)[destIdx];
						BOT_TELEPORT(player, wp.pos, true);
						bot.currentPos = wp.pos;
						return fmt::format("Bot '{}' teleported to wp {}/{} of {}|boat~depot ({},{},{}) type={}.",
							botName, destIdx, fromBoatRoute->size(), destName,
							wp.pos.x, wp.pos.y, wp.pos.z, waypointTypeName(wp.type));
					}
				}

				// Out of range — show what's available
				std::string info;
				if (toBoatRoute) {
					info += fmt::format("{}|depot~boat: {} wps (0-{})", bot.townName, toBoatRoute->size(), toBoatRoute->size() - 1);
				}
				if (fromBoatRoute) {
					auto destTown = g_game().map.towns.getTown(destId);
					if (!info.empty()) info += ", ";
					info += fmt::format("{}|boat~depot: {} wps (0-{})", destTown ? destTown->getName() : "?",
						fromBoatRoute->size(), fromBoatRoute->size() - 1);
				}
				if (info.empty()) info = "No depot~boat or boat~depot routes found";
				return fmt::format("Waypoint {} out of range. Available: {}", wpNum, info);
			}

			// Normal travel (no waypoint number)
			if (!hasTravelAccess(destId)) { // #282: Feyrist has a shrine stand, no dock
				auto town = g_game().map.towns.getTown(destId);
				return fmt::format("No travel position for '{}' (town {}).", town ? town->getName() : "?", destId);
			}

			if (destId == bot.townId) {
				auto town = g_game().map.towns.getTown(destId);
				return fmt::format("Bot '{}' is already in {} (town {}).", botName, town ? town->getName() : "?", destId);
			}
			// #336: level requirements stay (owner). startTravel refuses this too and logs it; say why here.
			if (destId == FEYRIST_TOWN_ID && bot.cachedLevel < FEYRIST_MIN_LEVEL) {
				startTravel(bot, destId); // the [FEYRIST_LEVEL_GATE] line
				return fmt::format("Bot '{}' is level {}: Feyrist needs {} (the gem storage is level-gated). Not travelling.",
					botName, bot.cachedLevel, FEYRIST_MIN_LEVEL);
			}
			startTravel(bot, destId);
			auto town = g_game().map.towns.getTown(destId);
			return fmt::format("Bot '{}' traveling to {} (town {}).", botName, town ? town->getName() : "?", destId);
		}

		// ---- goto x,y,z: Walk to coordinates ----
		if (command.size() > 5 && command.substr(0, 5) == "goto ") {
			if (!bot.active) return fmt::format("Bot '{}' is not active.", botName);
			auto args = command.substr(5);
			int x, y, z;
			if (sscanf(args.c_str(), "%d,%d,%d", &x, &y, &z) == 3) {
				// #211: take the bot over first. Setting IDLE alone left a TRAVELING / HUNTING bot's
				// city route in place (doIdle follows followingCityRoute before any walk target, so
				// the bot kept walking to the boat) and its old walk queue running.
				commandResetWalk(bot, player, /*dropCombat=*/true);
				// #307: the hunt ends in place, as for `teleport` and `pin on`. Setting IDLE alone (below)
				// kept the hunt's reservation (activeHunts_ / the spawn group) until the next reload, and a
				// party support was pulled straight back by the party's follow.
				commandEndHuntInPlace(bot, "goto");
				bot.walkTarget = Position(x, y, z);
				bot.hasWalkTarget = true;
				bot.currentPOI = nullptr;
				bot.pathFailCount = 0;
				bot.state = BotAIState::IDLE;
				// Seam 1 of 2 into the scoped route planner. An admin asking a specific bot to walk
				// to specific coordinates is the manual test trigger for it, and is rare enough to
				// need no rate limiting. Keyed on the exact target, so any other subsystem that
				// retargets this bot drops the claim automatically.
				s_plannerWalk[bot.guid] = bot.walkTarget;
				// The 2-minute stale-target guard keys on a HASH of the target tile, so re-issuing
				// a goto to the SAME tile would otherwise inherit the previous attempt's start time
				// and self-clear on the very next tick (observed: target set 16:06:05.768, cleared
				// 16:06:06.179 — 411ms). A newly issued walk always gets a fresh clock.
				s_walkTargetTimer.erase(bot.guid);
				// An operator goto is a new route: fresh walk-pause caps (#120). Pinned bots never
				// reach doActivityReroll's reset while walking, and chained gotos never idle.
				bot.pausesThisRoute = 0;
				bot.pausesThisRouteObserved = 0;
				return fmt::format("Bot '{}' walking to ({},{},{}).", botName, x, y, z);
			}
			return "Invalid goto format. Use: goto x,y,z";
		}

		// ---- teleport x,y,z: Instant teleport ----
		// ---- huntpatrol <scriptId> / testdie: #30 + #96 test drivers (bot_learning.cpp) ----
		if (command.rfind("huntpatrol ", 0) == 0 || command == "testdie" || command.rfind("aipause ", 0) == 0
		    || command.rfind("testmonster ", 0) == 0 || command.rfind("testhp ", 0) == 0) {
			return learningBotCommand(bot, player, botName, command);
		}
		// Expert PvP test drivers: pvphand / pvpskull / pvpstep / pvpstate (bot_pvptest.cpp).
		if (command.rfind("pvp", 0) == 0) {
			return pvpTestCommand(bot, player, command);
		}

		if (command.size() > 9 && command.substr(0, 9) == "teleport ") {
			auto args = command.substr(9);
			int x, y, z;
			if (sscanf(args.c_str(), "%d,%d,%d", &x, &y, &z) == 3) {
				Position dest(x, y, z);
				// #257: `teleport x,y,z` takes the bot over. A hunting bot used to be pulled straight
				// back by its hunt (TRAVEL_TO/PATROLLING teleport-to-patrol-start), so the hunt now
				// ends in place and an unpinned bot gets the same 5-min no-reroll hold as `stop`
				// (a pinned bot is held by its pin). `teleport x,y,z keephunt` is the old behaviour:
				// the hunt carries on from the new tile and may jump back to its patrol start.
				const bool keepHunt = args.find("keephunt") != std::string::npos;
				uint32_t endedScript = 0;
				// #211: drop the walk BEFORE the jump. A server teleport stops the walk event but
				// keeps listWalkDir, and writing bot.currentPos below hides the jump from
				// processBot's teleport detection, which would otherwise clear it: the bot stood
				// frozen on a dead queue (observed 4.5 min, pathLen=7, every later goto ignored).
				if (keepHunt) {
					commandResetWalk(bot, player);
				} else {
					// A fight the hunt was in ends with it (dropCombat), or the bot would chase its
					// old target from the new tile.
					const bool takesOver = bot.huntScriptId > 0 || bot.state == BotAIState::HUNTING
						|| bot.state == BotAIState::TRAVELING;
					commandResetWalk(bot, player, /*dropCombat=*/takesOver);
					endedScript = commandEndHuntInPlace(bot, "teleport");
					if (s_debugPinned.count(bot.guid) == 0) {
						bot.stopCooldownUntil = OTSYS_TIME() + 300000; // stay where the operator put it
					}
				}
				BOT_TELEPORT(player, dest, true);
				bot.currentPos = dest;
				bot.lastPos = dest;
				// Update townId based on new position
				uint32_t newTownId = findNearestTown(dest);
				if (newTownId > 0) {
					bot.townId = newTownId;
					auto town = g_game().map.towns.getTown(newTownId);
					bot.townName = town ? town->getName() : fmt::format("town {}", newTownId);
				}
				if (keepHunt) {
					return fmt::format("Bot '{}' teleported to ({},{},{}) town={} (hunt kept: script={}).",
						botName, x, y, z, bot.townName, bot.huntScriptId);
				}
				return fmt::format("Bot '{}' teleported to ({},{},{}) town={}{}{}.", botName, x, y, z, bot.townName,
					endedScript > 0 ? fmt::format(", hunt {} ended", endedScript) : std::string(),
					s_debugPinned.count(bot.guid) > 0 ? ", held by pin" : ", held 5 min (`resume` releases)");
			}
			return "Invalid teleport format. Use: teleport x,y,z [keephunt]";
		}

		// ---- navigate <poi>: Walk to POI in current city ----
		if (command.size() > 9 && command.substr(0, 9) == "navigate ") {
			if (!bot.active) return fmt::format("Bot '{}' is not active.", botName);
			auto args = command.substr(9);
			std::string argsLower = args;
			std::transform(argsLower.begin(), argsLower.end(), argsLower.begin(), ::tolower);

			auto& pois = getCityPOIs();
			auto it = pois.find(bot.townId);
			if (it == pois.end()) return fmt::format("No POIs defined for town {}.", bot.townId);

			// Find matching POI by type keyword or name substring
			const BotPOI* bestPoi = nullptr;
			for (const auto& poi : it->second) {
				std::string poiNameLower = poi.name;
				std::transform(poiNameLower.begin(), poiNameLower.end(), poiNameLower.begin(), ::tolower);

				// Match by POI type keyword
				if ((argsLower == "depot" && poi.type == POIType::DEPOT) ||
					(argsLower == "temple" && poi.type == POIType::TEMPLE) ||
					(argsLower == "boat" && poi.type == POIType::BOAT) ||
					(argsLower == "shop" && poi.type == POIType::SHOP) ||
					(argsLower == "npc" && poi.type == POIType::NPC)) {
					bestPoi = &poi;
					break;
				}
				// Match by name substring
				if (poiNameLower.find(argsLower) != std::string::npos) {
					bestPoi = &poi;
					break;
				}
			}

			if (!bestPoi) return fmt::format("POI '{}' not found in town {}.", args, bot.townId);

			bot.walkTarget = bestPoi->pos;
			bot.hasWalkTarget = true;
			bot.currentPOI = nullptr;
			bot.pathFailCount = 0;
			bot.followingCityRoute = false;
			bot.pendingNavDest = argsLower; // City route destination (e.g. "depot", "temple", "boat")
			bot.state = BotAIState::IDLE;
			return fmt::format("Bot '{}' navigating to '{}' ({},{},{}).", botName, bestPoi->name,
				bestPoi->pos.x, bestPoi->pos.y, bestPoi->pos.z);
		}

		// ---- poi: Detect nearest POI ----
		if (command == "poi") {
			auto& pois = getCityPOIs();
			auto it = pois.find(bot.townId);
			if (it == pois.end()) return fmt::format("No POIs for town {}.", bot.townId);

			const BotPOI* nearest = nullptr;
			int32_t nearestDist = INT32_MAX;
			for (const auto& poi : it->second) {
				int32_t dist = std::max(
					std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(poi.pos.x)),
					std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(poi.pos.y)));
				if (dist < nearestDist) {
					nearestDist = dist;
					nearest = &poi;
				}
			}

			if (nearest) {
				return fmt::format("Nearest POI: '{}' ({},{},{}) dist={}", nearest->name,
					nearest->pos.x, nearest->pos.y, nearest->pos.z, nearestDist);
			}
			return "No POIs found.";
		}

		// ---- stairs up|down: Floor change ----
		if (command == "stairs up" || command == "stairs down") {
			if (!bot.active) return fmt::format("Bot '{}' is not active.", botName);
			bool goDown = (command == "stairs down");
			Position targetPos = bot.currentPos;
			targetPos.z = goDown ? targetPos.z + 1 : targetPos.z - 1;
			startFloorChange(bot, goDown, targetPos);
			return fmt::format("Bot '{}' searching for stairs {} from z={}", botName,
				goDown ? "down" : "up", bot.currentPos.z);
		}

		// ---- seen: server truth of what this bot's @cast camera should show (#215) ----
		// Every creature ProtocolGame::canSee(pos) would accept from the bot's position (the same
		// floor/offset rule), minus the bot itself and what canSeeCreature hides. The harness diffs it
		// against the camera's `view` (client map) to find ghost / missing creatures.
		if (command == "seen") {
			auto pl = bot.getPlayer();
			if (!pl || pl->isRemoved()) return fmt::format("Bot '{}' has no body (hibernated?).", botName);
			const Position me = pl->getPosition();
			auto canSee = [&](const Position& p) {
				if (me.z <= MAP_INIT_SURFACE_LAYER) {
					if (p.z > MAP_INIT_SURFACE_LAYER) return false;
				} else if (std::abs(static_cast<int32_t>(me.z) - static_cast<int32_t>(p.z)) > MAP_LAYER_VIEW_LIMIT) {
					return false;
				}
				const int32_t off = static_cast<int32_t>(me.z) - static_cast<int32_t>(p.z);
				const int32_t x = p.x, y = p.y, mx = me.x, my = me.y;
				return x >= mx - MAP_MAX_CLIENT_VIEW_PORT_X + off && x <= mx + MAP_MAX_CLIENT_VIEW_PORT_X + 1 + off
					&& y >= my - MAP_MAX_CLIENT_VIEW_PORT_Y + off && y <= my + MAP_MAX_CLIENT_VIEW_PORT_Y + 1 + off;
			};
			std::string out;
			uint32_t n = 0;
			for (const auto& c : Spectators().find<Creature>(me, true, MAP_MAX_CLIENT_VIEW_PORT_X + 3,
					 MAP_MAX_CLIENT_VIEW_PORT_X + 4, MAP_MAX_CLIENT_VIEW_PORT_Y + 3, MAP_MAX_CLIENT_VIEW_PORT_Y + 4, /*useCache=*/false)) {
				if (!c || c == pl || c->isRemoved() || !pl->canSeeCreature(c)) continue;
				const Position& p = c->getPosition();
				if (!canSee(p)) continue;
				out += fmt::format("{} {},{},{}\n", c->getID(), p.x, p.y, p.z);
				n++;
			}
			return fmt::format("SEEN at={},{},{} n={} ms={}\n{}", me.x, me.y, me.z, n, OTSYS_TIME(), out);
		}

		// ---- scan [radius]: Scan for floor-change tiles ----
		if (command == "scan" || (command.size() > 5 && command.substr(0, 5) == "scan ")) {
			int32_t radius = FC_SCAN_RADIUS;
			if (command.size() > 5) {
				try { radius = std::stoi(command.substr(5)); } catch (...) {}
			}
			auto upTrans = findZTransitions(bot.currentPos, radius, false);
			auto downTrans = findZTransitions(bot.currentPos, radius, true);
			std::string result = fmt::format("Scan at ({},{},{}) radius={}:\n",
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, radius);
			result += fmt::format("  UP transitions: {}\n", upTrans.size());
			for (const auto& t : upTrans) {
				result += fmt::format("    {} at ({},{},{}) dist={}\n", t.type, t.pos.x, t.pos.y, t.pos.z, t.dist);
			}
			result += fmt::format("  DOWN transitions: {}\n", downTrans.size());
			for (const auto& t : downTrans) {
				result += fmt::format("    {} at ({},{},{}) dist={}\n", t.type, t.pos.x, t.pos.y, t.pos.z, t.dist);
			}
			return result;
		}

		// ---- step <dir>: Force single step ----
		if (command.size() > 5 && command.substr(0, 5) == "step ") {
			if (!bot.active) return fmt::format("Bot '{}' is not active.", botName);
			auto dirStr = command.substr(5);
			Direction dir;
			if (dirStr == "n" || dirStr == "north") dir = DIRECTION_NORTH;
			else if (dirStr == "s" || dirStr == "south") dir = DIRECTION_SOUTH;
			else if (dirStr == "e" || dirStr == "east") dir = DIRECTION_EAST;
			else if (dirStr == "w" || dirStr == "west") dir = DIRECTION_WEST;
			else if (dirStr == "ne" || dirStr == "northeast") dir = DIRECTION_NORTHEAST;
			else if (dirStr == "nw" || dirStr == "northwest") dir = DIRECTION_NORTHWEST;
			else if (dirStr == "se" || dirStr == "southeast") dir = DIRECTION_SOUTHEAST;
			else if (dirStr == "sw" || dirStr == "southwest") dir = DIRECTION_SOUTHWEST;
			else return fmt::format("Unknown direction: '{}'. Use: n/s/e/w/ne/nw/se/sw", dirStr);

			g_game().playerMove(player->getID(), dir);
			return fmt::format("Bot '{}' stepped {}.", botName, dirStr);
		}

		// ---- routeinfo: read-only dump of the bot's live navigation state ----
		// BOT_TELEPORT_TILE_SAFETY diagnostic. The Feyrist->Thais trip walks its city route
		// correctly all the way to the Feyrist exit shrine, then freezes at the earth hub one
		// tile from the flame waypoint the route already contains. The open question is whether
		// the route SURVIVED the shrine teleport or was wiped by the unexpected-jump branch
		// (bot_tick.cpp), and castLog only reaches cast viewers, so this surfaces it on demand.
		// Pure read-only: touches no bot state.
		if (command == "routeinfo") {
			std::string out = fmt::format("[ROUTEINFO] '{}' state={} town={} pos=({},{},{})\n",
				botName, static_cast<int>(bot.state), bot.townId,
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
			out += fmt::format("  followingCityRoute={} cityRouteIdx={} cityRouteWps={} lastRouteDestination='{}'\n",
				bot.followingCityRoute ? 1 : 0, bot.cityRouteIdx, bot.cityRouteWps.size(),
				bot.lastRouteDestination);
			if (!bot.cityRouteWps.empty()) {
				const size_t from = bot.cityRouteIdx > 1 ? bot.cityRouteIdx - 2 : 0;
				const size_t to = std::min(bot.cityRouteIdx + 3, bot.cityRouteWps.size());
				for (size_t i = from; i < to; ++i) {
					const auto& w = bot.cityRouteWps[i];
					out += fmt::format("   {}{:>3}: {:<10} ({},{},{}){}{}\n",
						i == bot.cityRouteIdx ? "->" : "  ", i, waypointTypeName(w.type),
						w.pos.x, w.pos.y, w.pos.z,
						w.isWalkOnFc ? " [walkOnFc]" : "",
						w.extraData.empty() ? "" : fmt::format(" [{}]", w.extraData));
				}
			}
			out += fmt::format("  travelPhase='{}' travelDestTown={} hasWalkTarget={} walkTarget=({},{},{})\n",
				bot.travelPhase, bot.travelDestTownId, bot.hasWalkTarget ? 1 : 0,
				bot.walkTarget.x, bot.walkTarget.y, bot.walkTarget.z);
			out += fmt::format("  huntScriptId={} huntPhase={} huntWaypointIdx={} pathFailCount={} fcState={}\n",
				bot.huntScriptId, static_cast<int>(bot.huntPhase), bot.huntWaypointIdx,
				bot.pathFailCount, static_cast<int>(bot.fcState));
			out += fmt::format("  nearShrineHub={} ShrineEntrance(storage)={}\n",
				botNearShrineHub(bot.currentPos) ? 1 : 0,
				player ? player->getStorageValue(STORAGE_SHRINE_ENTRANCE) : -999);
			botlog::debug("{}", out);
			return out;
		}

		// ---- loot: BOT_CORPSE_LOOT run state for this bot ----
		if (command == "loot") {
			auto it = s_lootRun.find(bot.guid);
			if (it == s_lootRun.end()) {
				return fmt::format("[LOOT] '{}' has no loot state (enable={} phase={})",
					botName, lootCfg_.enable ? "true" : "false", static_cast<int>(bot.huntPhase));
			}
			const auto& run = it->second;
			const int64_t now = OTSYS_TIME();
			const bool windowOpen = (bot.lastKillTime > 0 && now - bot.lastKillTime <= lootCfg_.windowMs)
				|| now < run.windowUntilMs;
			std::string out = fmt::format(
				"[LOOT] '{}' gate={} phase={} target={} window={} (sinceKill={}ms untilMs={})\n",
				botName, lootGatePasses(bot, player) ? "PASS" : "BLOCK",
				static_cast<int>(bot.huntPhase), bot.huntTargetId,
				windowOpen ? "OPEN" : "closed",
				bot.lastKillTime > 0 ? now - bot.lastKillTime : -1,
				run.windowUntilMs > now ? run.windowUntilMs - now : 0);
			out += fmt::format("[LOOT] candidates={} claimed={} blocked={} censusAge={}ms\n",
				run.candidates.size(), run.claimed.size(), run.blocked.size(),
				run.lastCensusMs ? now - run.lastCensusMs : -1);
			if (run.hasTarget) {
				out += fmt::format("[LOOT] walking to ({},{},{}) dist={} fails={} deadlineIn={}ms\n",
					run.pos.x, run.pos.y, run.pos.z,
					std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(run.pos.x)),
					         std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(run.pos.y))),
					run.fails, run.deadlineMs - now);
			} else {
				out += "[LOOT] no active walk run\n";
			}
			if (const auto& pend = run.adjPending.lock()) {
				out += fmt::format("[LOOT] adjacent pending id={} at ({},{},{}) opensIn={}ms\n",
					pend->getID(), run.adjPendingPos.x, run.adjPendingPos.y, run.adjPendingPos.z,
					run.adjOpenAtMs - now);
			}
			for (const auto& [weakCorpse, pos] : run.candidates) {
				const auto& c = weakCorpse.lock();
				if (!c) continue;
				out += fmt::format("  cand id={} at ({},{},{}) owner={} items={} lit={}\n",
					c->getID(), pos.x, pos.y, pos.z, c->getCorpseOwner(), c->size(),
					c->hasLootHighlight() ? 1 : 0);
			}
			botlog::debug("{}", out);
			return out;
		}

		// ---- use x,y,z: Use item at position (for testing sewer/ladder interaction) ----
		if (command.size() > 4 && command.substr(0, 4) == "use ") {
			if (!bot.active) return fmt::format("Bot '{}' is not active.", botName);
			auto args = command.substr(4);
			int x = 0, y = 0, z = 0;
			if (sscanf(args.c_str(), "%d,%d,%d", &x, &y, &z) == 3 && x > 0 && y > 0 && z >= 0) {
				Position usePos(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
				auto tile = g_game().map.getTile(usePos);
				if (!tile) return fmt::format("No tile at ({},{},{}).", x, y, z);

				// Find a usable item: check stacked items first (doors, etc.), then ladder, sewer, ground
				std::shared_ptr<Item> useItem;
				const auto* tileItems = tile->getItemList();
				if (tileItems && !tileItems->empty()) {
					useItem = *tileItems->rbegin(); // Top stacked item (most likely what player wants to use)
				}
				if (!useItem) useItem = findLadderItem(usePos);
				if (!useItem) useItem = findSewerItem(usePos);
				if (!useItem) {
					if (auto ground = tile->getGround()) {
						useItem = ground;
					}
				}
				if (!useItem) return fmt::format("No item to use at ({},{},{}).", x, y, z);

				g_actions().useItem(player, usePos, 0, useItem, false);
				return fmt::format("Bot '{}' used item {} at ({},{},{}).", botName, useItem->getID(), x, y, z);
			}
			return "Usage: use x,y,z";
		}

		// ---- tileinfo x,y,z: Dump tile items and flags for diagnostics ----
		if (command.size() > 9 && command.substr(0, 9) == "tileinfo ") {
			auto args = command.substr(9);
			int x = 0, y = 0, z = 0;
			if (sscanf(args.c_str(), "%d,%d,%d", &x, &y, &z) == 3 && x > 0 && y > 0 && z >= 0) {
				Position tilePos(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
				auto tile = g_game().map.getTile(tilePos);
				if (!tile) return fmt::format("No tile at ({},{},{}).", x, y, z);

				// #377 item 4: the action / unique id an item carries decides which script answers a use
				// (Actions::getAction: position, then uid, then aid, then item id), e.g. whether the Falcon
				// door (33363,31346,7) runs aid 4920 or quest_door.lua. Printed only when set.
				auto tileInfoIds = [](const std::shared_ptr<Item>& item) {
					const auto aid = item->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID);
					const auto uid = item->getAttribute<uint16_t>(ItemAttribute_t::UNIQUEID);
					std::string ids;
					if (aid != 0) {
						ids += fmt::format(" aid={}", aid);
					}
					if (uid != 0) {
						ids += fmt::format(" uid={}", uid);
					}
					if (Item::items[item->getID()].movable) {
						ids += " movable";
					}
					return ids;
				};
				std::string result = fmt::format("Tile ({},{},{}) flags: ", x, y, z);
				if (tile->hasFlag(TILESTATE_FLOORCHANGE_DOWN)) result += "FC_DOWN ";
				if (tile->hasFlag(TILESTATE_FLOORCHANGE_NORTH)) result += "FC_NORTH ";
				if (tile->hasFlag(TILESTATE_FLOORCHANGE_SOUTH)) result += "FC_SOUTH ";
				if (tile->hasFlag(TILESTATE_FLOORCHANGE_EAST)) result += "FC_EAST ";
				if (tile->hasFlag(TILESTATE_FLOORCHANGE_WEST)) result += "FC_WEST ";
				if (tile->hasFlag(TILESTATE_FLOORCHANGE_SOUTH_ALT)) result += "FC_SOUTH_ALT ";
				if (tile->hasFlag(TILESTATE_FLOORCHANGE_EAST_ALT)) result += "FC_EAST_ALT ";
				if (tile->hasFlag(TILESTATE_PROTECTIONZONE)) result += "PZ ";
				if (tile->hasFlag(TILESTATE_NOPVPZONE)) result += "NOPVP "; // the walk-through rule reads these
				if (tile->hasFlag(TILESTATE_PVPZONE)) result += "PVPZONE ";
				if (tile->hasFlag(TILESTATE_NOLOGOUT)) result += "NOLOGOUT ";
				if (!tile->hasFlag(TILESTATE_FLOORCHANGE)) result += "(none) ";

				if (auto ground = tile->getGround()) {
					const auto& it = Item::items[ground->getID()];
					result += fmt::format("| Ground: id={} name='{}' isLadder={} type={} fc={}{}",
						ground->getID(), it.name, it.isLadder() ? "yes" : "no",
						static_cast<int>(it.type), it.floorChange, tileInfoIds(ground));
				} else {
					result += "| Ground: none";
				}

				const auto* items = tile->getItemList();
				if (items && !items->empty()) {
					int idx = 0;
					for (const auto& item : *items) {
						const auto& it = Item::items[item->getID()];
						result += fmt::format(" | Item[{}]: id={} name='{}' isLadder={} type={} fc={}{}",
							idx++, item->getID(), it.name, it.isLadder() ? "yes" : "no",
							static_cast<int>(it.type), it.floorChange, tileInfoIds(item));
						if (idx >= 10) { result += " | ... (truncated)"; break; }
					}
				} else {
					result += " | Items: none";
				}
				return result;
			}
			return "Usage: tileinfo x,y,z";
		}

		// ---- scandoors [radius]: Scan nearby tiles for closed doors ----
		if (command.substr(0, 9) == "scandoors") {
			int32_t radius = 15;
			if (command.size() > 10) {
				radius = std::atoi(command.substr(10).c_str());
				if (radius < 1) radius = 1;
				if (radius > 30) radius = 30;
			}
			auto& doorTable = getDoorTable();
			std::string result = fmt::format("Scanning {}x{} area around ({},{},{}) for doors:",
				radius*2+1, radius*2+1, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
			int found = 0;
			for (int32_t ox = -radius; ox <= radius && found < 20; ox++) {
				for (int32_t oy = -radius; oy <= radius && found < 20; oy++) {
					Position checkPos(bot.currentPos.x + ox, bot.currentPos.y + oy, bot.currentPos.z);
					auto tile = g_game().map.getTile(checkPos);
					if (!tile) continue;
					auto items = tile->getItemList();
					if (!items) continue;
					for (auto& item : *items) {
						if (doorTable.count(item->getID())) {
							result += fmt::format(" | DOOR id={} at ({},{},{})",
								item->getID(), checkPos.x, checkPos.y, checkPos.z);
							found++;
						}
					}
				}
			}
			if (found == 0) result += " NONE found";
			return result;
		}

		// ---- placeitem <id> <x,y,z>: Place an item for testing ----
		if (command.size() > 10 && command.substr(0, 10) == "placeitem ") {
			auto args = command.substr(10);
			int itemId = 0, x = 0, y = 0, z = 0;
			if (sscanf(args.c_str(), "%d %d,%d,%d", &itemId, &x, &y, &z) == 4 && itemId > 0) {
				Position itemPos(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
				auto tile = g_game().map.getTile(itemPos);
				if (!tile) return fmt::format("No tile at ({},{},{})", x, y, z);
				auto newItem = Item::CreateItem(static_cast<uint16_t>(itemId), 1);
				if (!newItem) return fmt::format("Failed to create item {}", itemId);
				g_game().internalAddItem(tile, newItem, INDEX_WHEREEVER, FLAG_NOLIMIT);
				return fmt::format("Placed item {} at ({},{},{})", itemId, x, y, z);
			}
			return "Usage: placeitem <id> <x,y,z>";
		}

		// ---- removeitem <id> <x,y,z>: Remove an item for testing ----
		if (command.size() > 11 && command.substr(0, 11) == "removeitem ") {
			auto args = command.substr(11);
			int itemId = 0, x = 0, y = 0, z = 0;
			if (sscanf(args.c_str(), "%d %d,%d,%d", &itemId, &x, &y, &z) == 4 && itemId > 0) {
				Position itemPos(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
				auto tile = g_game().map.getTile(itemPos);
				if (!tile) return fmt::format("No tile at ({},{},{})", x, y, z);
				auto items = tile->getItemList();
				if (!items) return "No items on tile";
				for (auto& item : *items) {
					if (item->getID() == static_cast<uint16_t>(itemId)) {
						g_game().internalRemoveItem(item);
						return fmt::format("Removed item {} from ({},{},{})", itemId, x, y, z);
					}
				}
				return fmt::format("Item {} not found on tile", itemId);
			}
			return "Usage: removeitem <id> <x,y,z>";
		}

		// ---- spar <otherBot> | spar stop: #87 force a spar between two awake bots (pinned bots
		// spar ONLY this way). Both must be engine bots; the rest of the pairing rules apply except
		// the cooldown / rematch / chance / depot-radius gates. ----
		if (command == "spar stop") {
			if (!isSparring(bot.guid)) return fmt::format("Bot '{}' is not sparring.", botName);
			endSpar(bot.guid, "command");
			return fmt::format("Spar of '{}' ended.", botName);
		}
		if (command.size() > 5 && command.substr(0, 5) == "spar ") {
			std::string otherName = command.substr(5);
			BotState* otherPtr = nullptr;
			for (auto& b : bots_) {
				if (strcasecmp(b.name.c_str(), otherName.c_str()) == 0) { otherPtr = &b; break; }
			}
			if (!otherPtr) return fmt::format("Bot '{}' not found (spar partners must be bots).", otherName);
			return startSpar(bot, *otherPtr, /*forced=*/true);
		}

		// ---- #166 test hook: mwall x,y,z -- throw a magic wall rune at a tile (the bot's own rune,
		// one is given if it carries none; the wall cooldown is cleared). Same validity checks as a
		// gang wall: range, line of sight, no creature on the tile, not PZ / FC. ----
		if (command.rfind("mwall ", 0) == 0) {
			if (!player) return fmt::format("Bot '{}' has no Player.", botName);
			int x = 0, y = 0, z = 0;
			if (std::sscanf(command.c_str() + 6, "%d,%d,%d", &x, &y, &z) != 3) return "usage: mwall x,y,z";
			if (!findRuneInBackpack(player, 3180)) {
				if (auto rune = Item::CreateItem(3180, 3)) g_game().internalPlayerAddItem(player, rune, false);
			}
			s_pvpWallCd.erase(bot.guid);
			const Position tile(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
			const bool ok = pvpPlaceWallAt(bot, tile);
			if (ok) botlog::debug("[MWALL] bot='{}' tile=({},{},{}) forced=1", botName, x, y, z);
			return fmt::format("mwall ({},{},{}) by '{}': {} (lvl={} ml={} rune={})", x, y, z, botName,
				ok ? "PLACED" : "refused", player->getLevel(), player->getMagicLevel(),
				findRuneInBackpack(player, 3180) ? "yes" : "no");
		}

		// ---- pk <target name>: Force PK attack ----
		if (command.size() > 3 && command.substr(0, 3) == "pk ") {
			if (!bot.active) return fmt::format("Bot '{}' is not active.", botName);
			auto targetName = command.substr(3);
			auto target = g_game().getPlayerByName(targetName);
			if (!target) return fmt::format("Player '{}' not found or offline.", targetName);
			if (target->getID() == player->getID()) return "Cannot PK self.";
			if ((botcompat::expertPvpOn() && inHumanLedParty(bot)) || starterIslandPeace(bot, target->getPosition(), "command")
			    || !botcompat::preparePvp(player, target, botpvp::Intent::Focus))
				return "PvP target refused.";

			bot.pkTarget = target->getID();
			bot.combatDecision = "fight";
			bot.combatStartTime = OTSYS_TIME();
			bot.lastCombatProgress = OTSYS_TIME();
			bot.combatHpCheckTime = OTSYS_TIME();
			bot.combatHpBaseline = 0;
			bot.combatStalemateCount = 0;
			bot.pvpManaSpent = 0;
			if (!botcompat::expertPvpOn()) player->setSecureMode(false);
			bot.state = BotAIState::PK_ATTACK;
			return fmt::format("Bot '{}' attacking player '{}'.", botName, target->getName());
		}

		// ---- info: Show detailed state info ----
		if (command == "info") {
			auto upTrans = findZTransitions(bot.currentPos, 5, false);
			auto downTrans = findZTransitions(bot.currentPos, 5, true);
			std::string result = fmt::format("Bot '{}' info:\n", botName);
			result += fmt::format("  State: {} | Active: {} | Town: {} | Voc: {}\n",
				stateStr, bot.active ? "yes" : "no", bot.townId, bot.vocationId);
			result += fmt::format("  Pos: ({},{},{}) | HP: {}/{} | Mana: {}/{}\n",
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
				player->getHealth(), player->getMaxHealth(),
				player->getMana(), player->getMaxMana());
			result += fmt::format("  Walk target: {} | FC state: {}\n",
				bot.hasWalkTarget ? fmt::format("({},{},{})", bot.walkTarget.x, bot.walkTarget.y, bot.walkTarget.z) : "none",
				static_cast<int>(bot.fcState));
			result += fmt::format("  Nearby stairs: {} up, {} down (radius=5)\n", upTrans.size(), downTrans.size());
			if (bot.huntScriptId > 0) {
				std::string scriptName;
				for (const auto& s : huntScripts_) {
					if (s.id == bot.huntScriptId) { scriptName = s.name; break; }
				}
				result += fmt::format("  Hunt: '{}' script={} kills={} wp={}\n",
					scriptName, bot.huntScriptId, bot.huntKillCount, bot.huntWaypointIdx);
			}
			if (auto icf = iceFishing_.find(bot.guid); icf != iceFishing_.end()) {
				const auto& s = icf->second;
				const auto& tile = g_game().map.getTile(s.target);
				const auto& ground = tile ? tile->getGround() : nullptr;
				result += fmt::format("  IceFish: target=({},{},{}) ground={} casts={} picks={} ends_in={}s\n",
					s.target.x, s.target.y, s.target.z, ground ? ground->getID() : 0,
					s.casts, s.picks, std::max<int64_t>(0, (s.endsAtMs - OTSYS_TIME()) / 1000));
			}
			return result;
		}

		// ---- sequence <poi1,poi2,...>: Multi-leg navigation ----
		if (command.size() > 9 && command.substr(0, 9) == "sequence ") {
			if (!bot.active) return fmt::format("Bot '{}' is not active.", botName);
			auto args = command.substr(9);

			// Parse comma-separated POI names
			auto& pois = getCityPOIs();
			auto poiIt = pois.find(bot.townId);
			if (poiIt == pois.end()) return fmt::format("No POIs for town {}.", bot.townId);

			// Find the first POI in the sequence and navigate to it
			// (simplified: navigate to first POI; full sequence queue not yet implemented)
			std::istringstream ss(args);
			std::string poiName;
			std::vector<std::string> poiNames;
			while (std::getline(ss, poiName, ',')) {
				auto start = poiName.find_first_not_of(" \t");
				auto end = poiName.find_last_not_of(" \t");
				if (start != std::string::npos) {
					poiNames.push_back(poiName.substr(start, end - start + 1));
				}
			}

			if (poiNames.empty()) return "No POI names in sequence.";

			// Navigate to first POI
			std::string firstLower = poiNames[0];
			std::transform(firstLower.begin(), firstLower.end(), firstLower.begin(), ::tolower);
			const BotPOI* firstPoi = nullptr;
			for (const auto& poi : poiIt->second) {
				std::string poiNameLower = poi.name;
				std::transform(poiNameLower.begin(), poiNameLower.end(), poiNameLower.begin(), ::tolower);
				if ((firstLower == "depot" && poi.type == POIType::DEPOT) ||
					(firstLower == "temple" && poi.type == POIType::TEMPLE) ||
					(firstLower == "boat" && poi.type == POIType::BOAT) ||
					(firstLower == "shop" && poi.type == POIType::SHOP) ||
					poiNameLower.find(firstLower) != std::string::npos) {
					firstPoi = &poi;
					break;
				}
			}

			if (!firstPoi) return fmt::format("First POI '{}' not found.", poiNames[0]);

			bot.walkTarget = firstPoi->pos;
			bot.hasWalkTarget = true;
			bot.currentPOI = nullptr;
			bot.pathFailCount = 0;
			bot.state = BotAIState::IDLE;
			return fmt::format("Bot '{}' navigating to '{}' (first of {} POIs in sequence).", botName,
				firstPoi->name, poiNames.size());
		}

		// ---- routes: List available routes (from travel destinations) ----
		if (command == "routes") {
			auto& dests = getTravelDestinations();
			auto it = dests.find(bot.townId);
			if (it == dests.end()) return fmt::format("No travel routes from town {}.", bot.townId);

			std::string result = fmt::format("Routes from town {}:\n", bot.townId);
			for (uint32_t destId : it->second) {
				auto town = g_game().map.towns.getTown(destId);
				result += fmt::format("  → {} (town {})\n", town ? town->getName() : "?", destId);
			}
			return result;
		}

		return fmt::format("Unknown command: '{}'. \"/cavebot help\" lists all commands.", command);
	}

	return fmt::format("Bot '{}' not found.", botName);
}

// Cancel every dispatcher event this engine still owns.
//
// MUST run before the engine is destroyed and libbot_engine.so is dlclose()d. A scheduled
// lambda defined in the .so is doubly unsafe once that happens: it captured `this` (freed by
// destroyBotEngine, which runs BEFORE dlclose), and its own code lives in the unmapped text
// segment. Firing one crashed the server — SIGSEGV in botStartAutoWalk's lambda, reached from
// Dispatcher::executeScheduledEvents, faulting inside guidToIndex_.find.
//
// stopEvent is a no-op for an id that already fired (the callback clears the field first).
// A cancelled Task drops its std::function (the engine lambda) at once, but the Task itself
// stays queued until its due time -- which is why it must be allocated by the executable
// (botHostScheduleEvent, #50): its control block then points at a vtable that survives dlclose.
//
// !!! ANY new scheduling call in a bot_*.cpp TU MUST go through botHostScheduleEvent AND
// !!! register its event id here (or route through a core-binary trampoline like
// !!! Game::restartBotTickLoop) -- otherwise it silently reopens this crash. That is exactly how
// !!! the original bug happened: this drain loop existed and was correct, but the reload path
// !!! never reached it. The POST_BUILD gate rejects a direct Dispatcher scheduling call.
// #211: what an operator `teleport` / `goto` must drop so the command, not the bot's previous
// activity, owns the next tick. The mirror of processBot's unexpected-teleport branch, plus the
// pending walk-pause replay (it would re-issue the old queue) and the desync track. Journal:
// "[CMD_WALK_RESET]" when it actually dropped something (rare: operator commands only).
uint32_t BotEngine::commandEndHuntInPlace(BotState& bot, const char* why) {
	const bool wasTraveling = bot.state == BotAIState::TRAVELING;
	const uint32_t scriptId = bot.huntScriptId;
	const char* stateBefore = botStateName(bot.state);
	const auto phaseBefore = static_cast<int>(bot.huntPhase);
	// #318: a Roshamuul / two-leg journey is keyed by guid, not by state, so it outlived stop, teleport
	// and pin and was closed later as result=replaced by the next startTravel. The operator ends it here.
	const bool hadRosh = s_roshTrip.count(bot.guid) > 0;
	if (hadRosh) {
		closeRoshamuulTrip(bot, "cancelled", "live");
	}
	s_travelThenDest.erase(bot.guid);
	s_shrineCross.erase(bot.guid);
	// #307: a party SUPPORT gets the leader's takeover. Without it the party's follow pulled the bot
	// straight back to its leader after a teleport / goto / pin. Leaving through exitPartyHuntMode keeps
	// the party (the leader and the other members carry on) and logs [PARTY_EXIT] reason=<why>_command.
	const uint32_t supportParty = (!bot.isPartyHuntLeader && bot.partyHuntId > 0) ? bot.partyHuntId : 0;
	if (supportParty > 0) {
		exitPartyHuntMode(bot, /*sendHome=*/false, why == std::string_view("teleport") ? "teleport_command"
			: why == std::string_view("goto") ? "goto_command" : "pin_command");
	} else if (bot.partyHuntId == 0 && s_partyLeaderId.count(bot.guid) > 0) {
		exitPartyMode(bot); // a bot following a real player's party: the same pull-back
	}
	if (scriptId == 0 && bot.state != BotAIState::HUNTING && !wasTraveling) {
		if (supportParty > 0 || hadRosh) {
			botlog::debug("[CMD_HUNT_END] bot='{}' via={} script=0 state={} party={} rosh={} -> {}", bot.name, why,
				stateBefore, supportParty, hadRosh ? 1 : 0, botStateName(bot.state));
		}
		return 0;
	}
	// Same release `stop` performs, minus its teleportToTemple: the operator chose the tile.
	s_leavingPhaseStart.erase(bot.guid);
	s_leavingWpTimer.erase(bot.guid);
	s_huntTravelStart.erase(bot.guid);
	clearLureKiteState(bot.guid);
	if (scriptId > 0) {
		if (auto it = activeHunts_.find(scriptId); it != activeHunts_.end() && it->second == bot.guid) {
			activeHunts_.erase(it);
		}
		for (auto& s : huntScripts_) {
			if (s.id == scriptId && !s.spawnGroup.empty()) {
				if (auto it = activeSpawnGroups_.find(s.spawnGroup); it != activeSpawnGroups_.end() && it->second == bot.guid) {
					activeSpawnGroups_.erase(it);
				}
				break;
			}
		}
		trackNavEvent("hunt_abort", bot, scriptId, getHuntScriptName(bot, huntScripts_),
			bot.townId, "hunt", fmt::format("reason={} command kills={}", why, bot.huntKillCount));
	}
	if (bot.isPartyHuntLeader && bot.partyHuntId > 0) {
		dissolvePartyHunt(bot.partyHuntId, fmt::format("{}_command", why));
		bot.isPartyHuntLeader = false;
		bot.partyHuntId = 0;
		bot.partyRole = 0;
		bot.partyLeaderGuid = 0;
	}
	bot.huntScriptId = 0;
	bot.huntKillCount = 0;
	bot.huntTargetId = 0;
	bot.huntIgnoredMonsters.clear();
	bot.recoveryWaypoints.clear();
	bot.isRecoveryRoute = false;
	bot.pendingHuntAfterTravel = false;
	if (wasTraveling) {
		bot.travelDestTownId = 0;
		bot.travelPhase.clear();
		bot.travelDestVerified = false;
		bot.triedRouteSources.clear();
		bot.lastRouteDestination.clear();
	}
	bot.hasWalkTarget = false;
	bot.currentPOI = nullptr;
	bot.pathFailCount = 0;
	bot.state = bot.active ? BotAIState::IDLE : BotAIState::INACTIVE;
	botlog::debug("[CMD_HUNT_END] bot='{}' via={} script={} state={} phase={} party={} rosh={} -> {}", bot.name, why, scriptId,
		stateBefore, phaseBefore, supportParty, hadRosh ? 1 : 0, botStateName(bot.state));
	return scriptId;
}

void BotEngine::commandResetWalk(BotState& bot, const std::shared_ptr<Player>& player, bool dropCombat) {
	const size_t queued = player ? player->listWalkDir.size() : 0;
	const bool hadRoute = bot.followingCityRoute;
	const bool hadFc = bot.fcState != FloorChangeState::NONE;
	const bool hadPause = bot.pendingWalkPauseEventId != 0;
	zForgetBotPlanHistory(bot.guid, "operator"); // #213: the command, not the old plan history, owns the walk
	if (hadPause) {
		g_dispatcher().stopEvent(bot.pendingWalkPauseEventId);
		bot.pendingWalkPauseEventId = 0;
		walkPauseInfo_.erase(bot.guid);
	}
	if (queued > 0) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	if (hadFc) {
		resetFloorChange(bot);
	}
	// #238: the operator also takes the bot over from a house or shrine visit. A visit left running
	// turned the next `goto` into the visit's walk: planScopedWalk with the visit's EXACT-tile arrival
	// (maxDist 0) and doIdle's goto-arrival test switched off. nav213 wave 1 with a bot woken inside
	// house 2993: the 5-tile final leg to (32345,32246,6) failed 3 times in 1 s -- NPC Galuna (spawn
	// 32343,32245,6, walk radius 2) was standing on the exact tile -- and the goto gave up
	// ([HOUSE_VISIT_END] reason=giveup). Waves 2 and 3, with the visit gone, arrived.
	const bool hadVisit = isHouseVisiting(bot.guid) || isShrineVisiting(bot.guid);
	if (hadVisit) {
		endHouseVisit(bot.guid, "operator");
		endShrineVisit(bot.guid, "operator");
	}
	// #377 item 1: an Adventurer's Stone trip owns the whole tick (processBot returns right after
	// doAdventurerStone), so a `pin`, `teleport` or `goto` that left advStoneActive set never reached the
	// bot: one woken on the island stood frozen under its pin. The operator ends the trip where the bot
	// stands (`stop` already did); `pin off` sends a bot left on the island home (orphan rule, #253).
	if (bot.advStoneActive) {
		botlog::debug("[ADVSTONE] exit reason=operator bot={} virtual=0 town={} pos=({},{},{}) via=command", bot.name,
			bot.advStoneStartTownId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		endAdventurerStoneTrip(bot);
	}
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;
	bot.pendingNavDest.clear();
	clearWalkDesync(bot.guid);
	s_walkObsPending.erase(bot.guid);
	s_moveLastStep.erase(bot.guid);
	// The operator puts the bot in IDLE: a fight it was in is over. Without this the attacker id of
	// a fight interrupted by the command stayed set for good (observed: a camera bot walked a
	// whole 9-minute run unshaped, attackerId=268500739, because leisureState() saw a fight).
	const bool hadCombat = dropCombat && (bot.attackerId != 0 || bot.huntTargetId != 0);
	if (hadCombat) {
		bot.attackerId = 0;
		bot.huntTargetId = 0;
		bot.ignoredAttackerId = 0;
		bot.combatDecision.clear();
		bot.combatStartTime = 0;
		bot.hasPCPos = false;
		bot.hasFleeTarget = false;
		bot.fleeDirectional = false;
		s_returnPos.erase(bot.guid);
		s_returnStartTime.erase(bot.guid);
		if (player) {
			player->setAttackedCreature(nullptr);
			player->setFollowCreature(nullptr);
		}
	}
	if (queued > 0 || hadRoute || hadFc || hadPause || hadCombat || hadVisit) {
		botlog::debug("[CMD_WALK_RESET] bot='{}' queue={} route={} fc={} pause={} combat={} visit={} state={}",
			bot.name, queued, hadRoute ? 1 : 0, hadFc ? 1 : 0, hadPause ? 1 : 0, hadCombat ? 1 : 0,
			hadVisit ? 1 : 0, botStateName(bot.state));
	}
}

void BotEngine::cancelPendingDispatcherEvents() {
	uint32_t cancelled = 0;
	for (auto& bot : bots_) {
		if (bot.pendingWalkPauseEventId != 0) {
			g_dispatcher().stopEvent(bot.pendingWalkPauseEventId);
			bot.pendingWalkPauseEventId = 0;
			++cancelled;
		}
	}
	walkPauseInfo_.clear();
	if (cancelled > 0) {
		// Positive proof the drain ran, so a clean reload is verifiable as "cancelled N" rather
		// than merely "did not crash this time".
		botlog::info("[BotEngine] teardown: cancelled {} pending dispatcher event(s)", cancelled);
	}
}

void BotEngine::deactivateAll() {
	cancelPendingDispatcherEvents();
	botAudFlush(); // BOT_TEST_HARNESS: hand the audit tail to the sink before a reload tears down
	for (auto& bot : bots_) {
		if (bot.active) {
			forceDeactivateBot(bot.guid);
		}
	}
}
