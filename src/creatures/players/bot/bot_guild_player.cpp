/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_guild_player.cpp — #81 player guilds can opt in to bot members (epic #77, slice 3).
//
// INVITE   the stock way: a `guild_invites` row. The website writes it; in game the guild's leader or a
//          vice-leader says `/botguild invite <bot>` (talkactions/player/bot_guild.lua, #452) or PMs the bot
//          `ginvite` (bot_verb.cpp); both write the same row (async).
// DECIDE   every botGuildPlayersPollSec (and right after a verb invite) one job on the bot-DB worker
//          reads the invites to bots, every bot membership and the player guilds involved
//          (BotGuildStore::requestPlayers, polled). Each invite is accepted or declined here by
//          botguild::acceptInvite (bot_guildcore.hpp: already in a guild, no real members, at war,
//          bot cap, level gap; #452 dropped the bot-share and same-vocation rules) plus the transient rules
//          (bot not registered, #78 reconcile running, per-guild join cooldown -> the invite WAITS; a
//          recent decline, the accept roll).
// WRITE    only the bot's own rows, each op its own transaction: accept = lock the bot's players row
//          (the one FK parent lock, up front, as #78's fix), delete its invite, INSERT IGNORE its
//          membership at the guild's level-1 rank; decline = delete its invite; leave = delete its
//          membership row in THAT guild. Never a guild, rank, other member or invite of another player.
// MIRROR   the after-write snapshot is the truth: g_botPlayerGuildOfBot (sides: same guild = ally),
//          and the Players get Guild + rank (a Guild object is built only when no member has loaded it).
//          A membership that disappears (website kick, guild disbanded) takes the guild off the Player.
// CHAT     data/bot_chat/guild_talk.json (rule based, NO LLM): a join line, a bye line, ambient lines
//          and greetings while a real member has the guild channel open, keyword replies to real
//          members (game.cpp hook -> `guilds hear`). Rate limited per guild (gap, lines/hour).
// ASSIST   #452: #80 guild assist covers player guilds too (bot_guild_assist.cpp): a bot of the guild
//          that is attacked calls its guild's bots, and so does a REAL member who is hit by a player.
// RECONCILE a bot in a player guild is `locked` for botguild::plan (never moved); a bot in a bot guild
//          declines every player invite; nothing here runs while the #78 reconcile is writing.
//
// Runtime switch `/cavebot guilds players on|off|status` (starts from botGuildPlayersEnable). Off = no
// query, no write, no line; memberships stay as they are (the stock login still loads them).
// Telemetry [GUILD_PLAYER]. Test hooks: `guilds playerinvite <guild>;<bot>`, `guilds playerkick <bot>`,
// `guilds playerpoll`, `guilds playersay <bot>[;<kind>]`, `guilds playerhear <player>;<text>`,
// `guilds playercmd <player>;<invite|kick|list>[;<bot>]` (what `/botguild` runs, as that player).
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

#include "creatures/players/grouping/guild.hpp"

#include <fstream>

namespace {
	constexpr int64_t GP_RESULT_POLL_MS = 250;
	constexpr int64_t GP_JOB_TIMEOUT_MS = 120000;
	constexpr int64_t GP_FIRST_POLL_DELAY_MS = 20000; // after an engine load: let the #78 reconcile go first
	constexpr int64_t GP_DECLINE_MEMORY_MS = 3600000; // a re-invite within an hour is declined again
	constexpr int64_t GP_CHAT_SCAN_MS = 5000;
	constexpr int64_t GP_SUMMARY_MS = 60000;
	constexpr size_t GP_MAX_PENDING = 64;
	constexpr size_t GP_RECENT_LINES = 6;
	constexpr int64_t GP_CMD_GAP_MS = 2000; // #452 `/botguild`: one command per player per 2 s
	std::unordered_map<uint32_t, int64_t> s_gpCmdLast; // player guid -> last `/botguild` command

	uint64_t gpKey(uint32_t bot, uint32_t guild) {
		return (static_cast<uint64_t>(bot) << 32) | guild;
	}

	uint32_t gpBotAccount() {
		return static_cast<uint32_t>(g_configManager().getNumber(BOT_HOUSE_ACCOUNT_ID));
	}

	uint32_t gpCfg(ConfigKey_t k, int64_t lo, int64_t hi) {
		return static_cast<uint32_t>(std::clamp<int64_t>(g_configManager().getNumber(k), lo, hi));
	}

	const char* gpOpName(uint8_t k) {
		switch (k) {
			case 0: return "invite";
			case 1: return "accept";
			case 2: return "decline";
			default: return "leave";
		}
	}

	// A Guild a bot Player holds stays in g_game's map, so the next stock login of a member finds THIS
	// object instead of loading a second one (the #435 split, for player guilds).
	void gpKeepRegistered(const std::shared_ptr<Guild>& guild) {
		if (guild && !g_game().getGuild(guild->getId())) {
			g_game().addGuild(guild);
		}
	}

	const char* vocWord(uint8_t base) {
		switch (base) {
			case 1: return "sorcerer";
			case 2: return "druid";
			case 3: return "paladin";
			case 4: return "knight";
			case BOT_BASE_VOC_MONK: return "monk";
			default: return "adventurer";
		}
	}

	// ---- data/bot_chat/guild_talk.json -------------------------------------------------------------
	struct GuildTalkReply {
		std::string id;
		std::vector<std::vector<std::string>> words; // phrases (token lists), any one matches
		std::vector<std::string> lines;
		int32_t chancePct = -1; // -1 = the config's replyChancePct
	};
	struct GuildTalk {
		bool loaded = false;
		int64_t ambientMinMs = 900000;
		int64_t ambientMaxMs = 2400000;
		int64_t minGapMs = 20000;
		uint32_t maxLinesPerHour = 12;
		int64_t typingMinMs = 1500;
		int64_t typingMaxMs = 5000;
		uint32_t replyChancePct = 35;
		uint32_t nameReplyChancePct = 90;
		uint32_t greetChancePct = 35;
		bool offlineBotsSpeak = true;
		std::map<std::string, std::vector<std::string>> lines;
		std::vector<GuildTalkReply> replies;
		size_t lineCount = 0;
	};
	GuildTalk s_gtalk;

	// lower-case words: letters and digits; an apostrophe is dropped inside a word (I'm -> im)
	std::vector<std::string> gtTokens(const std::string& s) {
		std::vector<std::string> out;
		std::string cur;
		for (const char ch : s) {
			const auto c = static_cast<unsigned char>(ch);
			if (std::isalnum(c)) {
				cur += static_cast<char>(std::tolower(c));
			} else if (c == '\'') {
				continue;
			} else if (!cur.empty()) {
				out.push_back(std::move(cur));
				cur.clear();
			}
		}
		if (!cur.empty()) {
			out.push_back(std::move(cur));
		}
		return out;
	}

	bool gtHasPhrase(const std::vector<std::string>& toks, const std::vector<std::string>& phrase) {
		if (phrase.empty() || phrase.size() > toks.size()) {
			return false;
		}
		for (size_t i = 0; i + phrase.size() <= toks.size(); ++i) {
			bool ok = true;
			for (size_t k = 0; k < phrase.size() && ok; ++k) {
				ok = toks[i + k] == phrase[k];
			}
			if (ok) {
				return true;
			}
		}
		return false;
	}

	std::vector<std::string> gtStrings(const nlohmann::json& arr) {
		std::vector<std::string> out;
		if (arr.is_array()) {
			for (const auto& l : arr) {
				if (l.is_string() && !l.get<std::string>().empty()) {
					out.push_back(l.get<std::string>());
				}
			}
		}
		return out;
	}

	void loadGuildTalk() {
		s_gtalk = GuildTalk {};
		const std::string path = "data/bot_chat/guild_talk.json";
		std::ifstream file(path);
		if (!file.is_open()) {
			botlog::warn("[GUILD_PLAYER] {} not found: bots in player guilds stay silent", path);
			return;
		}
		nlohmann::json doc;
		try {
			file >> doc;
		} catch (const nlohmann::json::exception& e) {
			botlog::error("[GUILD_PLAYER] {} does not parse ({}): bots in player guilds stay silent", path, e.what());
			return;
		}
		if (doc.contains("config") && doc["config"].is_object()) {
			const auto& c = doc["config"];
			auto num = [&c](const char* k, int64_t def, int64_t lo, int64_t hi) -> int64_t {
				return c.contains(k) && c[k].is_number_integer() ? std::clamp<int64_t>(c[k].get<int64_t>(), lo, hi) : def;
			};
			s_gtalk.ambientMinMs = num("ambientMinSec", 900, 60, 86400) * 1000;
			s_gtalk.ambientMaxMs = std::max(s_gtalk.ambientMinMs, num("ambientMaxSec", 2400, 60, 86400) * 1000);
			s_gtalk.minGapMs = num("minGapSec", 20, 3, 3600) * 1000;
			s_gtalk.maxLinesPerHour = static_cast<uint32_t>(num("maxLinesPerHour", 12, 1, 200));
			s_gtalk.typingMinMs = num("typingMinMs", 1500, 0, 30000);
			s_gtalk.typingMaxMs = std::max(s_gtalk.typingMinMs, num("typingMaxMs", 5000, 0, 30000));
			s_gtalk.replyChancePct = static_cast<uint32_t>(num("replyChancePct", 35, 0, 100));
			s_gtalk.nameReplyChancePct = static_cast<uint32_t>(num("nameReplyChancePct", 90, 0, 100));
			s_gtalk.greetChancePct = static_cast<uint32_t>(num("greetChancePct", 35, 0, 100));
			if (c.contains("offlineBotsSpeak") && c["offlineBotsSpeak"].is_boolean()) {
				s_gtalk.offlineBotsSpeak = c["offlineBotsSpeak"].get<bool>();
			}
		}
		if (doc.contains("lines") && doc["lines"].is_object()) {
			for (auto it = doc["lines"].begin(); it != doc["lines"].end(); ++it) {
				auto v = gtStrings(it.value());
				s_gtalk.lineCount += v.size();
				if (!v.empty()) {
					s_gtalk.lines[it.key()] = std::move(v);
				}
			}
		}
		if (doc.contains("replies") && doc["replies"].is_array()) {
			for (const auto& r : doc["replies"]) {
				if (!r.is_object() || !r.contains("id") || !r["id"].is_string()) {
					continue;
				}
				GuildTalkReply rep;
				rep.id = r["id"].get<std::string>();
				for (const auto& w : gtStrings(r.contains("words") ? r["words"] : nlohmann::json())) {
					auto toks = gtTokens(w);
					if (!toks.empty()) {
						rep.words.push_back(std::move(toks));
					}
				}
				rep.lines = gtStrings(r.contains("lines") ? r["lines"] : nlohmann::json());
				if (r.contains("chance") && r["chance"].is_number_integer()) {
					rep.chancePct = std::clamp(r["chance"].get<int32_t>(), 0, 100);
				}
				if (!rep.words.empty() && !rep.lines.empty()) {
					s_gtalk.lineCount += rep.lines.size();
					s_gtalk.replies.push_back(std::move(rep));
				}
			}
		}
		s_gtalk.loaded = true;
	}

	const std::vector<std::string>* gtLines(const std::string& kind) {
		if (kind.rfind("reply:", 0) == 0) {
			const std::string id = kind.substr(6);
			for (const auto& r : s_gtalk.replies) {
				if (r.id == id) {
					return &r.lines;
				}
			}
			return nullptr;
		}
		const auto it = s_gtalk.lines.find(kind);
		return it != s_gtalk.lines.end() ? &it->second : nullptr;
	}

	std::string gtRender(std::string t, const std::vector<std::pair<std::string, std::string>>& vars) {
		for (const auto& [k, v] : vars) {
			size_t pos = 0;
			while ((pos = t.find(k, pos)) != std::string::npos) {
				t.replace(pos, k.size(), v);
				pos += v.size();
			}
		}
		return t;
	}

	std::string firstName(const std::string& n) {
		const auto sp = n.find(' ');
		return sp == std::string::npos ? n : n.substr(0, sp);
	}

	int64_t gtTyping() {
		return uniform_random(static_cast<int32_t>(s_gtalk.typingMinMs), static_cast<int32_t>(s_gtalk.typingMaxMs));
	}

	std::vector<std::string> splitSemi(const std::string& s) {
		std::vector<std::string> out;
		size_t start = 0;
		while (start <= s.size()) {
			size_t sep = s.find_first_of(";|", start);
			out.push_back(botCsvTrim(s.substr(start, sep == std::string::npos ? std::string::npos : sep - start)));
			if (sep == std::string::npos) {
				break;
			}
			start = sep + 1;
		}
		return out;
	}
} // namespace

// ============================================================================
// lifecycle
// ============================================================================

void BotEngine::loadGuildPlayers() {
	const int64_t now = OTSYS_TIME();
	gpOn_ = g_configManager().getBoolean(BOT_GUILD_PLAYERS_ENABLE);
	g_botPlayerGuildOfBot.clear();
	loadGuildTalk();
	gpNextPollMs_ = now + GP_FIRST_POLL_DELAY_MS;
	gpNextSummaryMs_ = now + GP_SUMMARY_MS;
	gpStatus_ = gpOn_ ? "on (first read in 20 s)" : "off (botGuildPlayersEnable = false)";
	if (gpOn_) {
		botlog::debug("[GUILD_PLAYER] switch on (botGuildPlayersEnable = true) talk={} lines={} replies={}",
			s_gtalk.loaded ? "loaded" : "missing", s_gtalk.lineCount, s_gtalk.replies.size());
	}
}

bool BotEngine::guildPlayerBusy(uint32_t botGuid) const {
	for (const auto& op : gpQueue_) {
		if (op.botGuid == botGuid) {
			return true;
		}
	}
	for (const auto& op : gpInFlight_) {
		if (op.botGuid == botGuid) {
			return true;
		}
	}
	return false;
}

void BotEngine::tickGuildPlayers(int64_t nowMs) {
	if (!gpOn_ && gpPhase_ == GpPhase::IDLE && gpPending_.empty()) {
		return;
	}
	if (gpPhase_ != GpPhase::IDLE) {
		if (nowMs >= gpNextResultPollMs_) {
			gpNextResultPollMs_ = nowMs + GP_RESULT_POLL_MS;
			BotGuildStore::PlayersResult res;
			if (g_botGuildStore().takePlayersResult(gpTicket_, res)) {
				handleGuildPlayerResult(res, nowMs);
			} else if (nowMs - gpJobStartMs_ > GP_JOB_TIMEOUT_MS) {
				botlog::error("[GUILD_PLAYER] FAILED job: no answer from the bot-DB worker in {} s ({} op(s) dropped); next read in {} s",
					GP_JOB_TIMEOUT_MS / 1000, gpInFlight_.size(), gpCfg(BOT_GUILD_PLAYERS_POLL_SEC, 10, 3600));
				gp60s_.failed++;
				gpTotal_.failed++;
				gpInFlight_.clear();
				gpPhase_ = GpPhase::IDLE;
				gpNextPollMs_ = nowMs + gpCfg(BOT_GUILD_PLAYERS_POLL_SEC, 10, 3600) * 1000LL;
			}
		}
	} else if (gpOn_ && (!gpQueue_.empty() || gpPollNow_ || nowMs >= gpNextPollMs_)) {
		startGuildPlayerJob(nowMs);
	}
	if (!gpPending_.empty() || (gpOn_ && nowMs >= gpNextChatScanMs_)) {
		tickGuildPlayerChat(nowMs);
	}
	if (nowMs >= gpNextSummaryMs_) {
		gpNextSummaryMs_ = nowMs + GP_SUMMARY_MS;
		const auto& s = gp60s_;
		if (s.polls + s.invites + s.accepted + s.declined + s.waited + s.left + s.removed + s.failed + s.lines + s.heard > 0) {
			botlog::debug("[GUILD_PLAYER] 60s polls={} invites={} accepted={} declined={} waited={} left={} removed={} failed={} "
				"lines={} replies={} heard={} skipped={} members={} guilds={}",
				s.polls, s.invites, s.accepted, s.declined, s.waited, s.left, s.removed, s.failed, s.lines, s.replies, s.heard,
				s.skipped, g_botPlayerGuildOfBot.size(), gpGuilds_.size());
		}
		gp60s_ = {};
	}
}

void BotEngine::startGuildPlayerJob(int64_t nowMs) {
	gpInFlight_ = std::move(gpQueue_);
	gpQueue_.clear();
	const uint32_t acct = gpBotAccount();
	std::vector<std::vector<std::string>> ops;
	ops.reserve(gpInFlight_.size());
	for (const auto& op : gpInFlight_) {
		switch (op.kind) {
			case GpOpKind::INVITE:
				ops.push_back(op.guildId != 0 ? botguild::inviteStatements(op.botGuid, op.guildId)
				                              : botguild::inviteByNameStatements(op.botGuid, op.guildName, acct, botcompat::worldId()));
				break;
			case GpOpKind::ACCEPT:
				ops.push_back(botguild::acceptStatements(op.botGuid, op.guildId, op.rankId));
				break;
			case GpOpKind::DECLINE:
				ops.push_back(botguild::declineStatements(op.botGuid, op.guildId));
				break;
			case GpOpKind::LEAVE:
				ops.push_back(botguild::leaveStatements(op.botGuid, op.guildId));
				break;
		}
	}
	gpTicket_ = g_botGuildStore().requestPlayers(acct, std::move(ops));
	gpPhase_ = gpInFlight_.empty() ? GpPhase::READING : GpPhase::WRITING;
	gpJobStartMs_ = nowMs;
	gpNextResultPollMs_ = nowMs + GP_RESULT_POLL_MS;
	gpPollNow_ = false;
	gp60s_.polls++;
	gpTotal_.polls++;
	gpStatus_ = gpInFlight_.empty() ? "reading" : fmt::format("writing {} op(s)", gpInFlight_.size());
}

void BotEngine::handleGuildPlayerResult(BotGuildStore::PlayersResult& res, int64_t nowMs) {
	gpPhase_ = GpPhase::IDLE;
	gpNextPollMs_ = nowMs + gpCfg(BOT_GUILD_PLAYERS_POLL_SEC, 10, 3600) * 1000LL;
	std::vector<GpOp> ops = std::move(gpInFlight_);
	gpInFlight_.clear();

	auto botName = [this](uint32_t guid) -> std::string {
		if (const auto* b = getBotState(guid)) {
			return b->name;
		}
		if (const auto p = resolveBotPlayer(guid)) {
			return p->getName();
		}
		return std::to_string(guid);
	};
	auto guildName = [this](uint32_t gid, const std::string& fallback = std::string()) -> std::string {
		const auto it = gpGuilds_.find(gid);
		if (it != gpGuilds_.end()) {
			return it->second.name;
		}
		return fallback.empty() ? std::to_string(gid) : fallback;
	};
	// a PM from the bot to the player who asked in game (verb invite / kick)
	auto tellSpeaker = [this](uint32_t speakerId, uint32_t botGuid, const std::string& kind, const std::string& guild) {
		if (speakerId == 0) {
			return;
		}
		const auto sp = g_game().getPlayerByID(speakerId);
		const auto bp = resolveBotPlayer(botGuid);
		const auto* lines = gtLines(kind);
		if (!lines) {
			lines = gtLines(kind.rfind("decline_", 0) == 0 ? "decline" : kind);
		}
		if (!sp || !bp || !lines || lines->empty()) {
			return;
		}
		const std::string msg = gtRender((*lines)[uniform_random(0, static_cast<int32_t>(lines->size()) - 1)],
			{ { "%player", sp->getName() }, { "%guild", guild }, { "%bot", firstName(bp->getName()) } });
		sp->sendPrivateMessage(bp, TALKTYPE_PRIVATE_FROM, msg);
	};

	if (!res.snapshot.ok) {
		botlog::error("[GUILD_PLAYER] FAILED read: {} ({} op(s) in the job); next read in {} s", res.snapshot.error, ops.size(),
			gpCfg(BOT_GUILD_PLAYERS_POLL_SEC, 10, 3600));
		gp60s_.failed++;
		gpTotal_.failed++;
		gpStatus_ = "failed read (" + res.snapshot.error + ")";
		for (const auto& op : ops) {
			gpLeaveReason_.erase(op.botGuid);
		}
		return;
	}

	// The members after the job (to verify accepts) — computed from the snapshot before it is adopted.
	std::unordered_map<uint32_t, uint32_t> memberAfter;
	for (const auto& m : res.snapshot.members) {
		memberAfter[m.playerId] = m.guildId;
	}
	std::vector<const GpOp*> joined;
	for (size_t i = 0; i < ops.size(); ++i) {
		const GpOp& op = ops[i];
		const BotGuildStore::OpResult r = i < res.ops.size() ? res.ops[i] : BotGuildStore::OpResult {};
		const std::string gname = guildName(op.guildId, op.guildName);
		if (!r.committed) {
			botlog::warn("[GUILD_PLAYER] FAILED op={} bot='{}' guild='{}' err={} statement={} (rolled back): {}",
				gpOpName(static_cast<uint8_t>(op.kind)), botName(op.botGuid), gname, r.errorCode, r.failedAt,
				r.errorText.empty() ? std::string("unknown error") : r.errorText);
			gp60s_.failed++;
			gpTotal_.failed++;
			if (op.kind == GpOpKind::ACCEPT) {
				gpJoinCooldownUntil_.erase(op.guildId); // the slot was never used
			}
			if (op.kind == GpOpKind::LEAVE) {
				gpLeaveReason_.erase(op.botGuid);
			}
			tellSpeaker(op.speakerId, op.botGuid, "failed", gname);
			continue;
		}
		switch (op.kind) {
			case GpOpKind::INVITE:
				botlog::debug("[GUILD_PLAYER] invite-written bot='{}' guild='{}' from={} (decided from the next read)", botName(op.botGuid),
					gname, op.speakerId != 0 ? "ingame" : "admin");
				break;
			case GpOpKind::ACCEPT: {
				const auto it = memberAfter.find(op.botGuid);
				if (it != memberAfter.end() && it->second == op.guildId) {
					joined.push_back(&op);
				} else {
					botlog::debug("[GUILD_PLAYER] accept-lost bot='{}' guild='{}' (the bot was in guild {} by the write; nothing written)",
						botName(op.botGuid), gname, it != memberAfter.end() ? it->second : 0);
					gpJoinCooldownUntil_.erase(op.guildId);
					tellSpeaker(op.speakerId, op.botGuid, "decline_already_in_guild", gname);
				}
				break;
			}
			case GpOpKind::DECLINE:
				tellSpeaker(op.speakerId, op.botGuid, "decline_" + op.reason, gname);
				break;
			case GpOpKind::LEAVE:
				break; // logged by the adopt (the membership is gone from the snapshot)
		}
		if (op.kind == GpOpKind::ACCEPT || op.kind == GpOpKind::DECLINE) {
			gpInviter_.erase(gpKey(op.botGuid, op.guildId));
		}
	}

	// #448: a membership the engine did not write this job (website accept, GM SQL, a stock in-game
	// accept) is picked up by the adopt below; say so, so it is not a silent change. The first read
	// after an engine load only gets a count: everything is "new" to a fresh engine.
	{
		std::unordered_set<uint32_t> joinedNow;
		for (const GpOp* op : joined) {
			joinedNow.insert(op->botGuid);
		}
		const bool firstRead = !gpHaveSnap_;
		uint32_t adoptedN = 0;
		for (const auto& m : res.snapshot.members) {
			if (m.botOwned || joinedNow.contains(m.playerId)) {
				continue;
			}
			const auto prev = g_botPlayerGuildOfBot.find(m.playerId);
			if (prev != g_botPlayerGuildOfBot.end() && prev->second == m.guildId) {
				continue;
			}
			adoptedN++;
			if (firstRead) {
				continue;
			}
			std::string gname = std::to_string(m.guildId);
			for (const auto& g : res.snapshot.guilds) {
				if (g.id == m.guildId) {
					gname = g.name;
					break;
				}
			}
			std::string rname = "?";
			for (const auto& r : res.snapshot.ranks) {
				if (r.id == m.rankId && r.guildId == m.guildId) {
					rname = r.name;
					break;
				}
			}
			botlog::debug("[GUILD_PLAYER] adopted bot='{}' guild='{}' rank='{}' was={} (a membership written outside the engine)",
				botName(m.playerId), gname, rname, prev != g_botPlayerGuildOfBot.end() ? guildName(prev->second) : std::string("none"));
		}
		if (firstRead && adoptedN > 0) {
			botlog::debug("[GUILD_PLAYER] adopted {} membership(s) from the first read after the engine load", adoptedN);
		}
	}

	adoptGuildPlayerSnapshot(res.snapshot, nowMs);

	for (const GpOp* op : joined) {
		const std::string gname = guildName(op->guildId);
		const auto p = resolveBotPlayer(op->botGuid);
		const auto rank = p && p->getGuildRank() ? p->getGuildRank()->name : std::string("?");
		botlog::debug("[GUILD_PLAYER] joined bot='{}' guild='{}' rank='{}' inviter={} applied={} dbMs={}", botName(op->botGuid), gname, rank,
			op->speakerId != 0 ? "ingame" : "website", p && p->getGuild() && p->getGuild()->getId() == op->guildId ? "yes" : "no",
			res.dbUs / 1000);
		gp60s_.accepted++;
		gpTotal_.accepted++;
		tellSpeaker(op->speakerId, op->botGuid, "accept_pm", gname);
		queueGuildPlayerLine(op->guildId, op->botGuid, "join", "", gtTyping() + 2000, true);
	}

	decideGuildPlayerInvites(nowMs);
	gpStatus_ = fmt::format("idle (members={} guilds={} invites={} queued={})", g_botPlayerGuildOfBot.size(), gpGuilds_.size(),
		gpSnap_.invites.size(), gpQueue_.size());
}

// ============================================================================
// snapshot -> memory
// ============================================================================

void BotEngine::adoptGuildPlayerSnapshot(const botguild::PlayerSnapshot& snap, int64_t nowMs) {
	(void)nowMs;
	gpSnap_ = snap;
	gpHaveSnap_ = true;
	gpGuilds_.clear();
	for (const auto& g : snap.guilds) {
		gpGuilds_[g.id] = g;
	}
	std::unordered_map<uint32_t, uint32_t> next;
	std::unordered_map<uint32_t, uint32_t> rankOf;
	for (const auto& m : snap.members) {
		if (!m.botOwned) {
			next[m.playerId] = m.guildId;
			rankOf[m.playerId] = m.rankId;
		}
	}
	std::unordered_set<uint32_t> touch;
	for (const auto& [guid, gid] : g_botPlayerGuildOfBot) {
		touch.insert(guid);
		const auto it = next.find(guid);
		if (it != next.end() && it->second == gid) {
			continue;
		}
		const auto lr = gpLeaveReason_.find(guid);
		const std::string reason = lr != gpLeaveReason_.end() ? lr->second : std::string("by_guild");
		const auto bs = getBotState(guid);
		botlog::debug("[GUILD_PLAYER] {} bot='{}' guild='{}' reason={}{}", lr != gpLeaveReason_.end() ? "left" : "removed",
			bs ? bs->name : std::to_string(guid), gpGuilds_.contains(gid) ? gpGuilds_[gid].name : std::to_string(gid), reason,
			lr != gpLeaveReason_.end() ? "" : " (website kick, disband or a rank/guild change outside the engine)");
		if (lr != gpLeaveReason_.end()) {
			gp60s_.left++;
			gpTotal_.left++;
			gpLeaveReason_.erase(lr);
		} else {
			gp60s_.removed++;
			gpTotal_.removed++;
		}
	}
	for (const auto& [guid, gid] : next) {
		touch.insert(guid);
	}
	g_botPlayerGuildOfBot = std::move(next);
	gpRankOfBot_ = std::move(rankOf);
	for (const uint32_t guid : touch) {
		const auto p = resolveBotPlayer(guid);
		if (!p) {
			continue; // not registered: the stock login reads the membership when it loads
		}
		const auto it = g_botPlayerGuildOfBot.find(guid);
		applyPlayerGuild(p, it != g_botPlayerGuildOfBot.end() ? it->second : 0, gpRankOfBot_.contains(guid) ? gpRankOfBot_[guid] : 0);
	}
	// Leave reasons of ops whose bot was not a member any more (nothing to log) do not linger.
	std::erase_if(gpLeaveReason_, [&](const auto& kv) { return !guildPlayerBusy(kv.first) && !g_botPlayerGuildOfBot.contains(kv.first); });
}

bool BotEngine::applyPlayerGuild(const std::shared_ptr<Player>& player, uint32_t guildId, uint32_t rankId) {
	const auto cur = player->getGuild();
	if (guildId == 0) {
		// Only a PLAYER guild is ever taken off here (a bot guild is #78's: applyBotGuild).
		if (cur && !g_botGuildSides.contains(cur->getId())) {
			player->setGuild(nullptr);
			gpKeepRegistered(cur);
			botGuildOnlineSync(player, "player_guild");
			return true;
		}
		return false;
	}
	if (cur && g_botGuildSides.contains(cur->getId())) {
		return false; // memory holds a bot guild; the DB says otherwise -> the next #78 apply settles it
	}
	const auto info = gpGuilds_.find(guildId);
	std::shared_ptr<Guild> guild = g_game().getGuild(guildId);
	if (!guild && cur && cur->getId() == guildId) {
		guild = cur; // the Player holds it, g_game dropped it (last real member logged out): put it back
		g_game().addGuild(guild);
	}
	bool made = false;
	if (!guild) {
		if (info == gpGuilds_.end()) {
			return false;
		}
		guild = botHostMakeGuild(guildId, info->second.name);
		made = true;
	}
	for (const auto& r : gpSnap_.ranks) {
		if (r.guildId != guildId) {
			continue;
		}
		if (const auto rk = guild->getRankById(r.id)) {
			rk->name = r.name;
		} else {
			guild->addRank(r.id, r.name, static_cast<uint8_t>(r.level));
		}
	}
	if (made) {
		if (info != gpGuilds_.end()) {
			botcompat::setGuildMotd(guild, info->second.motd);
		}
		g_game().addGuild(guild);
	}
	if (info != gpGuilds_.end()) {
		guild->setMemberCount(info->second.humans + info->second.bots);
	}
	bool changed = false;
	if (cur != guild) {
		// a new membership, or the same guild id under a second object (re-pointed to g_game's)
		player->setGuild(guild);
		if (cur && cur->getId() != guildId) {
			gpKeepRegistered(cur);
		}
		changed = true;
	}
	if (player->getGuild() != guild) {
		return changed; // the guild has no level-1 rank: setGuild refused (stock rule)
	}
	botGuildOnlineSync(player, "player_guild");
	auto rank = guild->getRankById(rankId);
	if (!rank) {
		rank = guild->getRankByLevel(1);
	}
	if (rank && player->getGuildRank() != rank) {
		player->setGuildRank(rank);
		changed = true;
	}
	return changed;
}

// ============================================================================
// invites
// ============================================================================

void BotEngine::decideGuildPlayerInvites(int64_t nowMs) {
	if (!gpOn_ || gpSnap_.invites.empty()) {
		return;
	}
	botguild::InviteRules rules;
	rules.maxBots = gpCfg(BOT_GUILD_PLAYERS_MAX_BOTS, 1, 100);
	rules.maxLevelRatio = gpCfg(BOT_GUILD_PLAYERS_MAX_LEVEL_RATIO, 0, 1000);
	const uint32_t acceptPct = gpCfg(BOT_GUILD_PLAYERS_ACCEPT_PCT, 0, 100);
	const int64_t cooldownMs = gpCfg(BOT_GUILD_PLAYERS_JOIN_COOLDOWN_SEC, 0, 86400) * 1000LL;
	const bool reconcileRunning = guildPhase_ == GuildPhase::READING || guildPhase_ == GuildPhase::WRITING
		|| guildPhase_ == GuildPhase::RETRY_WAIT;

	std::unordered_set<uint32_t> inGuild;
	for (const auto& m : gpSnap_.members) {
		inGuild.insert(m.playerId);
	}
	std::unordered_map<uint32_t, uint32_t> pendingJoins;
	std::unordered_set<uint32_t> decidedBots;
	for (const auto& inv : gpSnap_.invites) {
		const uint64_t key = gpKey(inv.playerId, inv.guildId);
		const auto gi = gpGuilds_.find(inv.guildId);
		if (gi == gpGuilds_.end()) {
			continue;
		}
		const std::string& gname = gi->second.name;
		const auto p = resolveBotPlayer(inv.playerId);
		const std::string from = gpInviter_.contains(key) ? "ingame" : "website";
		// botInfo/guildInfo (#448): the bot's lv/voc and the guild's humans/bots/topLevel, as the accept and decline
		// lines carry them (only where the bot is resolved, i.e. the guild_cooldown wait)
		auto wait = [&](const char* why, const std::string& botInfo = std::string(), const std::string& guildInfo = std::string()) {
			auto& last = gpWaitLogged_[key];
			if (last != why) {
				last = why;
				botlog::debug("[GUILD_PLAYER] invite bot='{}'{} guild='{}'{} from={} -> wait reason={} (the invite stays)",
					p ? p->getName() : std::to_string(inv.playerId), botInfo, gname, guildInfo, from, why);
				gp60s_.waited++;
				gpTotal_.waited++;
			}
		};
		if (!p) {
			wait("not_registered"); // like an offline player: decided when the bot is loaded
			continue;
		}
		if (reconcileRunning) {
			wait("reconcile_running");
			continue;
		}
		if (decidedBots.contains(inv.playerId) || guildPlayerBusy(inv.playerId)) {
			wait("other_invite");
			continue;
		}
		botguild::InviteInput in;
		in.botLevel = p->getLevel();
		in.inAnyGuild = inGuild.contains(inv.playerId) || g_botGuildOfBot.contains(inv.playerId) || p->getGuild() != nullptr;
		in.pendingJoins = pendingJoins[inv.guildId];
		auto d = botguild::acceptInvite(rules, gi->second, in);
		std::string reason = d.reason;
		if (d.verdict == botguild::InviteVerdict::ACCEPT) {
			const auto dl = gpDeclinedUntil_.find(key);
			const auto cd = gpJoinCooldownUntil_.find(inv.guildId);
			if (dl != gpDeclinedUntil_.end() && dl->second > nowMs) {
				d.verdict = botguild::InviteVerdict::DECLINE;
				reason = "recent_decline";
			} else if (cd != gpJoinCooldownUntil_.end() && cd->second > nowMs) {
				wait("guild_cooldown", fmt::format(" lv{} {}", in.botLevel, vocWord(getBaseVocation(static_cast<uint8_t>(p->getVocationId())))),
					fmt::format(" humans={} bots={} topLevel={} cooldownLeft={}s", gi->second.humans, gi->second.bots, gi->second.maxHumanLevel,
						(cd->second - nowMs + 999) / 1000));
				continue;
			} else if (static_cast<uint32_t>(uniform_random(1, 100)) > acceptPct) {
				d.verdict = botguild::InviteVerdict::DECLINE;
				reason = "chance";
			}
		}
		uint32_t rankId = 0;
		if (d.verdict == botguild::InviteVerdict::ACCEPT) {
			for (const auto& r : gpSnap_.ranks) {
				if (r.guildId == inv.guildId && r.level == 1 && (rankId == 0 || r.id < rankId)) {
					rankId = r.id;
				}
			}
			if (rankId == 0) {
				d.verdict = botguild::InviteVerdict::DECLINE;
				reason = "no_member_rank";
			}
		}
		decidedBots.insert(inv.playerId);
		gpWaitLogged_.erase(key);
		gp60s_.invites++;
		gpTotal_.invites++;
		GpOp op;
		op.botGuid = inv.playerId;
		op.guildId = inv.guildId;
		op.speakerId = gpInviter_.contains(key) ? gpInviter_[key] : 0;
		if (d.verdict == botguild::InviteVerdict::ACCEPT) {
			op.kind = GpOpKind::ACCEPT;
			op.rankId = rankId;
			pendingJoins[inv.guildId]++;
			gpJoinCooldownUntil_[inv.guildId] = nowMs + cooldownMs;
		} else {
			op.kind = GpOpKind::DECLINE;
			op.reason = reason;
			gpDeclinedUntil_[key] = nowMs + GP_DECLINE_MEMORY_MS;
			gp60s_.declined++;
			gpTotal_.declined++;
		}
		botlog::debug("[GUILD_PLAYER] invite bot='{}' lv{} {} guild='{}' humans={} bots={} topLevel={} war={} from={} -> {} reason={}",
			p->getName(), in.botLevel, vocWord(getBaseVocation(static_cast<uint8_t>(p->getVocationId()))), gname, gi->second.humans,
			gi->second.bots, gi->second.maxHumanLevel, gi->second.atWar ? 1 : 0, from, d.verdict == botguild::InviteVerdict::ACCEPT ? "accept" : "decline", reason);
		gpQueue_.push_back(std::move(op));
	}
	if (gpDeclinedUntil_.size() > 4096) {
		std::erase_if(gpDeclinedUntil_, [nowMs](const auto& kv) { return kv.second <= nowMs; });
	}
}

// ============================================================================
// guild channel
// ============================================================================

size_t BotEngine::sayGuildPlayerLine(uint32_t guildId, uint32_t botGuid, const std::string& text) {
	const auto bp = resolveBotPlayer(botGuid);
	if (!bp || !bp->getGuild() || bp->getGuild()->getId() != guildId) {
		return 0;
	}
	const auto ch = g_chat().getChannel(bp, CHANNEL_GUILD);
	if (!ch) {
		return 0; // nobody has the guild channel open
	}
	const auto rank = bp->getGuildRank();
	const SpeakClasses type = rank && rank->level > 1 ? TALKTYPE_CHANNEL_O : TALKTYPE_CHANNEL_Y;
	size_t n = 0;
	for (const auto& [uid, u] : ch->getUsers()) {
		if (u) {
			u->sendToChannel(bp, type, text, CHANNEL_GUILD);
			if (!u->isBotPlayer()) {
				++n;
			}
		}
	}
	return n;
}

bool BotEngine::queueGuildPlayerLine(uint32_t guildId, uint32_t botGuid, const std::string& kind, const std::string& player,
	int64_t delayMs, bool force) {
	if (!s_gtalk.loaded) {
		return false;
	}
	const int64_t now = OTSYS_TIME();
	auto& cg = gpChat_[guildId];
	while (!cg.hour.empty() && now - cg.hour.front() > 3600000) {
		cg.hour.pop_front();
	}
	if (!force) {
		if (cg.lastLineMs != 0 && now - cg.lastLineMs < s_gtalk.minGapMs) {
			return false;
		}
		if (cg.hour.size() >= s_gtalk.maxLinesPerHour) {
			return false;
		}
		for (const auto& pl : gpPending_) {
			if (pl.guildId == guildId) {
				return false;
			}
		}
	}
	if (gpPending_.size() >= GP_MAX_PENDING) {
		return false;
	}
	const auto* lines = gtLines(kind);
	const auto bp = resolveBotPlayer(botGuid);
	if (!lines || lines->empty() || !bp) {
		return false;
	}
	// a line not said recently in this guild (falls back to any)
	std::vector<const std::string*> fresh;
	for (const auto& l : *lines) {
		if (std::find(cg.recent.begin(), cg.recent.end(), l) == cg.recent.end()) {
			fresh.push_back(&l);
		}
	}
	const std::string& tmpl = fresh.empty() ? (*lines)[uniform_random(0, static_cast<int32_t>(lines->size()) - 1)]
	                                        : *fresh[uniform_random(0, static_cast<int32_t>(fresh.size()) - 1)];
	const auto bs = getBotState(botGuid);
	const auto gi = gpGuilds_.find(guildId);
	const std::string text = gtRender(tmpl, {
		{ "%player", player.empty() ? std::string("all") : firstName(player) },
		{ "%guild", gi != gpGuilds_.end() ? gi->second.name : std::string("guild") },
		{ "%bot", firstName(bp->getName()) },
		{ "%level", std::to_string(bp->getLevel()) },
		{ "%vocation", vocWord(getBaseVocation(static_cast<uint8_t>(bp->getVocationId()))) },
		{ "%town", bs && !bs->townName.empty() ? bs->townName : std::string("town") },
	});
	cg.recent.push_back(tmpl);
	while (cg.recent.size() > GP_RECENT_LINES) {
		cg.recent.pop_front();
	}
	cg.lastLineMs = now + delayMs;
	cg.hour.push_back(now);
	cg.lastBot = botGuid;
	gpPending_.push_back({ now + delayMs, guildId, botGuid, text, kind });
	return true;
}

void BotEngine::tickGuildPlayerChat(int64_t nowMs) {
	for (auto it = gpPending_.begin(); it != gpPending_.end();) {
		if (it->dueMs > nowMs) {
			++it;
			continue;
		}
		if (gpOn_) {
			const size_t n = sayGuildPlayerLine(it->guildId, it->botGuid, it->text);
			const auto bs = getBotState(it->botGuid);
			const auto gi = gpGuilds_.find(it->guildId);
			botlog::debug("[GUILD_PLAYER] say bot='{}' guild='{}' kind={} listeners={} text='{}'", bs ? bs->name : std::to_string(it->botGuid),
				gi != gpGuilds_.end() ? gi->second.name : std::to_string(it->guildId), it->kind, n, it->text);
			gp60s_.lines++;
			gpTotal_.lines++;
			if (it->kind.rfind("reply:", 0) == 0 || it->kind == "name") {
				gp60s_.replies++;
				gpTotal_.replies++;
			}
		}
		it = gpPending_.erase(it);
	}
	if (!gpOn_ || nowMs < gpNextChatScanMs_) {
		return;
	}
	gpNextChatScanMs_ = nowMs + GP_CHAT_SCAN_MS;
	if (!s_gtalk.loaded || g_botPlayerGuildOfBot.empty()) {
		return;
	}
	// guild -> its bots that may speak now
	std::map<uint32_t, std::vector<uint32_t>> botsOf;
	for (const auto& [guid, gid] : g_botPlayerGuildOfBot) {
		const auto p = resolveBotPlayer(guid);
		if (!p || !p->getGuild() || p->getGuild()->getId() != gid) {
			continue;
		}
		const bool inWorld = g_game().getPlayerByID(p->getID()) == p;
		if (inWorld || s_gtalk.offlineBotsSpeak) {
			botsOf[gid].push_back(guid);
		}
	}
	for (auto& [gid, bots] : botsOf) {
		auto& cg = gpChat_[gid];
		const auto bp = resolveBotPlayer(bots.front());
		const auto ch = bp ? g_chat().getChannel(bp, CHANNEL_GUILD) : nullptr;
		std::vector<std::shared_ptr<Player>> humans;
		if (ch) {
			for (const auto& [uid, u] : ch->getUsers()) {
				if (u && !u->isBotPlayer()) {
					humans.push_back(u);
				}
			}
		}
		auto pickBot = [&]() -> uint32_t {
			if (bots.size() > 1) {
				std::vector<uint32_t> others;
				for (uint32_t b : bots) {
					if (b != cg.lastBot) {
						others.push_back(b);
					}
				}
				return others[uniform_random(0, static_cast<int32_t>(others.size()) - 1)];
			}
			return bots.front();
		};
		std::unordered_set<uint32_t> now;
		for (const auto& h : humans) {
			now.insert(h->getGUID());
		}
		if (!cg.seeded) {
			// the first look after an engine load greets nobody
			cg.seen = std::move(now);
			cg.seeded = true;
			cg.nextAmbientMs = nowMs + uniform_random(static_cast<int32_t>(s_gtalk.ambientMinMs / 1000), static_cast<int32_t>(s_gtalk.ambientMaxMs / 1000)) * 1000LL;
			continue;
		}
		for (const auto& h : humans) {
			if (cg.seen.contains(h->getGUID())) {
				continue;
			}
			if (static_cast<uint32_t>(uniform_random(1, 100)) <= s_gtalk.greetChancePct) {
				queueGuildPlayerLine(gid, pickBot(), "greet", h->getName(), gtTyping() + 3000, false);
			}
			break; // at most one greeting per look
		}
		cg.seen = std::move(now);
		if (nowMs >= cg.nextAmbientMs) {
			cg.nextAmbientMs = nowMs + uniform_random(static_cast<int32_t>(s_gtalk.ambientMinMs / 1000), static_cast<int32_t>(s_gtalk.ambientMaxMs / 1000)) * 1000LL;
			if (!humans.empty()) {
				queueGuildPlayerLine(gid, pickBot(), "ambient", "", gtTyping(), false);
			}
		}
	}
}

std::string BotEngine::onGuildChannelSay(uint32_t playerId, const std::string& text, bool force) {
	if (!gpOn_ || !s_gtalk.loaded) {
		return "off";
	}
	const auto sp = g_game().getPlayerByID(playerId);
	if (!sp || sp->isBotPlayer()) {
		return "no_speaker";
	}
	const auto g = sp->getGuild();
	if (!g || g_botGuildSides.contains(g->getId())) {
		return "no_guild";
	}
	const uint32_t gid = g->getId();
	std::vector<uint32_t> bots;
	for (const auto& [guid, pg] : g_botPlayerGuildOfBot) {
		if (pg != gid) {
			continue;
		}
		const auto p = resolveBotPlayer(guid);
		if (p && p->getGuild() && p->getGuild()->getId() == gid && (s_gtalk.offlineBotsSpeak || g_game().getPlayerByID(p->getID()) == p)) {
			bots.push_back(guid);
		}
	}
	if (bots.empty()) {
		return "no_bot";
	}
	gp60s_.heard++;
	gpTotal_.heard++;
	const auto toks = gtTokens(text);
	uint32_t named = 0;
	for (uint32_t guid : bots) {
		const auto p = resolveBotPlayer(guid);
		const auto full = gtTokens(p->getName());
		if (!full.empty() && (gtHasPhrase(toks, full) || (full.front().size() >= 3 && gtHasPhrase(toks, { full.front() })))) {
			named = guid;
			break;
		}
	}
	const GuildTalkReply* rep = nullptr;
	for (const auto& r : s_gtalk.replies) {
		for (const auto& w : r.words) {
			if (gtHasPhrase(toks, w)) {
				rep = &r;
				break;
			}
		}
		if (rep) {
			break;
		}
	}
	if (!named && !rep) {
		return "no_match";
	}
	uint32_t who = named;
	std::string kind = rep ? "reply:" + rep->id : "name";
	uint32_t chance = named ? s_gtalk.nameReplyChancePct : (rep->chancePct >= 0 ? static_cast<uint32_t>(rep->chancePct) : s_gtalk.replyChancePct);
	if (!who) {
		// prefer a bot that is in the world
		std::vector<uint32_t> awake;
		for (uint32_t b : bots) {
			const auto p = resolveBotPlayer(b);
			if (p && g_game().getPlayerByID(p->getID()) == p) {
				awake.push_back(b);
			}
		}
		const auto& pool = awake.empty() ? bots : awake;
		who = pool[uniform_random(0, static_cast<int32_t>(pool.size()) - 1)];
	}
	const auto bs = getBotState(who);
	const std::string botName = bs ? bs->name : std::to_string(who);
	if (!force && static_cast<uint32_t>(uniform_random(1, 100)) > chance) {
		botlog::debug("[GUILD_PLAYER] hear player='{}' guild='{}' match={} -> skip reason=chance ({}%)", sp->getName(), g->getName(), kind, chance);
		gp60s_.skipped++;
		gpTotal_.skipped++;
		return "skip:chance";
	}
	const int64_t delay = gtTyping();
	if (!queueGuildPlayerLine(gid, who, kind, sp->getName(), delay, force)) {
		botlog::debug("[GUILD_PLAYER] hear player='{}' guild='{}' match={} -> skip reason=rate", sp->getName(), g->getName(), kind);
		gp60s_.skipped++;
		gpTotal_.skipped++;
		return "skip:rate";
	}
	botlog::debug("[GUILD_PLAYER] hear player='{}' guild='{}' match={} -> bot='{}' in {} ms", sp->getName(), g->getName(), kind, botName, delay);
	return fmt::format("queued {} for '{}' in {} ms", kind, botName, delay);
}

// ============================================================================
// PM verbs (bot_verb.cpp): `ginvite`, `gkick`
// ============================================================================

std::string BotEngine::guildPlayerVerb(BotState& b, const std::shared_ptr<Player>& bp, const std::shared_ptr<Player>& speaker,
	const std::string& verb, std::string& result) {
	if (!gpOn_) {
		result = "refused:guilds_off";
		return "I'm not joining any guild right now.";
	}
	const auto sg = speaker->getGuild();
	const auto srank = speaker->getGuildRank();
	if (!sg) {
		result = "refused:no_guild";
		return "You're not in a guild.";
	}
	const bool officer = srank && srank->level >= 2;
	const uint32_t botPlayerGuild = g_botPlayerGuildOfBot.contains(b.guid) ? g_botPlayerGuildOfBot[b.guid] : 0;
	if (verb == "ginvite") {
		if (botPlayerGuild == sg->getId() || (bp && bp->getGuild() == sg)) {
			result = "refused:already_member";
			return "I'm already in your guild.";
		}
		if (!officer) {
			result = "refused:not_leader";
			return "Only your guild leader or a vice-leader can invite me.";
		}
		if (g_botGuildOfBot.contains(b.guid) || botPlayerGuild != 0 || (bp && bp->getGuild())) {
			result = "refused:in_guild";
			return "I'm already in a guild, sorry.";
		}
		if (guildPlayerBusy(b.guid)) {
			result = "busy";
			return "Give me a moment.";
		}
		GpOp op;
		op.kind = GpOpKind::INVITE;
		op.botGuid = b.guid;
		op.guildId = sg->getId();
		op.speakerId = speaker->getID();
		gpQueue_.push_back(op);
		gpInviter_[gpKey(b.guid, sg->getId())] = speaker->getID();
		gpWaitLogged_.erase(gpKey(b.guid, sg->getId()));
		botlog::debug("[GUILD_PLAYER] verb ginvite from='{}' rank='{}' bot='{}' guild='{}' -> invite row queued", speaker->getName(),
			srank->name, b.name, sg->getName());
		result = "ok:invite";
		const auto* lines = gtLines("invite_ack");
		return lines && !lines->empty() ? (*lines)[uniform_random(0, static_cast<int32_t>(lines->size()) - 1)] : std::string("Let me think about it.");
	}
	// gkick
	if (botPlayerGuild != sg->getId()) {
		result = "refused:not_your_guild";
		return "I'm not in your guild.";
	}
	if (!officer) {
		result = "refused:not_leader";
		return "Only your guild leader or a vice-leader can remove me.";
	}
	if (guildPlayerBusy(b.guid)) {
		result = "busy";
		return "Give me a moment.";
	}
	// the goodbye goes out now, while the bot is still in the channel
	if (const auto* lines = gtLines("bye"); lines && !lines->empty()) {
		const std::string text = gtRender((*lines)[uniform_random(0, static_cast<int32_t>(lines->size()) - 1)],
			{ { "%player", firstName(speaker->getName()) }, { "%guild", sg->getName() }, { "%bot", firstName(b.name) } });
		const size_t n = sayGuildPlayerLine(sg->getId(), b.guid, text);
		botlog::debug("[GUILD_PLAYER] say bot='{}' guild='{}' kind=bye listeners={} text='{}'", b.name, sg->getName(), n, text);
	}
	GpOp op;
	op.kind = GpOpKind::LEAVE;
	op.botGuid = b.guid;
	op.guildId = sg->getId();
	op.speakerId = speaker->getID();
	op.reason = "kicked_ingame";
	gpQueue_.push_back(op);
	gpLeaveReason_[b.guid] = "kicked_ingame";
	botlog::debug("[GUILD_PLAYER] verb gkick from='{}' rank='{}' bot='{}' guild='{}' -> leave queued", speaker->getName(), srank->name,
		b.name, sg->getName());
	result = "ok:leave";
	return fmt::format("Alright, I'm leaving {}. Take care!", sg->getName());
}

// ============================================================================
// /cavebot guilds players|hear|player*
// ============================================================================

std::string BotEngine::guildPlayersCommand(const std::string& sub, const std::string& args) {
	auto findBot = [this](const std::string& n) -> BotState* {
		for (auto& b : bots_) {
			if (!b.resident && strcasecmp(b.name.c_str(), n.c_str()) == 0) { // A resident joins no guild
				return &b;
			}
		}
		return nullptr;
	};
	if (sub == "hear") {
		// internal: game.cpp's guild-channel hook. `<playerCreatureId> <text>`
		const auto sp = args.find(' ');
		if (sp == std::string::npos) {
			return "usage: guilds hear <playerId> <text>";
		}
		uint32_t id = 0;
		try {
			id = static_cast<uint32_t>(std::stoul(args.substr(0, sp)));
		} catch (...) {
			return "usage: guilds hear <playerId> <text>";
		}
		return onGuildChannelSay(id, args.substr(sp + 1), false);
	}
	if (sub == "players") {
		if (args == "on" || args == "off") {
			const bool on = args == "on";
			if (on != gpOn_) {
				gpOn_ = on;
				if (on) {
					gpPollNow_ = true;
					gpStatus_ = "on (reading now)";
				} else {
					gpQueue_.clear();
					gpPending_.clear();
					gpInviter_.clear();
					g_botPlayerGuildOfBot.clear(); // sides neutral again; memberships stay as they are
					gpStatus_ = "off (runtime)";
				}
			}
			botlog::debug("[GUILD_PLAYER] switch {} (runtime; botGuildPlayersEnable={} is the default at every engine load)", on ? "on" : "off",
				g_configManager().getBoolean(BOT_GUILD_PLAYERS_ENABLE) ? "true" : "false");
			return fmt::format("[GUILD_PLAYER] switch={}", on ? "on" : "off");
		}
		if (!args.empty() && args != "status") {
			return "usage: guilds players [on|off|status]";
		}
		std::string out = fmt::format("[GUILD_PLAYER] switch={} status={} phase={} talk={} lines={} replies={} members={} guilds={} invites={} "
		                              "queued={} pending={} total: polls={} invites={} accepted={} declined={} waited={} left={} removed={} "
		                              "failed={} lines={} heard={}\n",
			gpOn_ ? "on" : "off", gpStatus_, static_cast<int>(gpPhase_), s_gtalk.loaded ? "loaded" : "missing", s_gtalk.lineCount,
			s_gtalk.replies.size(), g_botPlayerGuildOfBot.size(), gpGuilds_.size(), gpSnap_.invites.size(), gpQueue_.size(), gpPending_.size(),
			gpTotal_.polls, gpTotal_.invites, gpTotal_.accepted, gpTotal_.declined, gpTotal_.waited, gpTotal_.left, gpTotal_.removed,
			gpTotal_.failed, gpTotal_.lines, gpTotal_.heard);
		out += fmt::format("  rules: maxBots={} acceptPct={} maxLevelRatio={} joinCooldownSec={} pollSec={} refuseAtWar=yes\n",
			gpCfg(BOT_GUILD_PLAYERS_MAX_BOTS, 1, 100), gpCfg(BOT_GUILD_PLAYERS_ACCEPT_PCT, 0, 100),
			gpCfg(BOT_GUILD_PLAYERS_MAX_LEVEL_RATIO, 0, 1000), gpCfg(BOT_GUILD_PLAYERS_JOIN_COOLDOWN_SEC, 0, 86400),
			gpCfg(BOT_GUILD_PLAYERS_POLL_SEC, 10, 3600));
		std::map<uint32_t, std::string> names;
		for (const auto& [guid, gid] : g_botPlayerGuildOfBot) {
			const auto bs = getBotState(guid);
			auto& s = names[gid];
			s += (s.empty() ? "" : ", ") + (bs ? bs->name : std::to_string(guid));
		}
		for (const auto& [gid, g] : gpGuilds_) {
			out += fmt::format("  id={} '{}' humans={} bots={} topLevel={} war={} botsHere=[{}]\n", gid, g.name, g.humans, g.bots,
				g.maxHumanLevel, g.atWar ? 1 : 0, names.contains(gid) ? names[gid] : std::string());
		}
		return out;
	}
	if (sub == "playercmd") {
		// #452 the player command `/botguild` (data/scripts/talkactions/player/bot_guild.lua) runs this as the
		// speaker: `playercmd <player>;<invite|kick|list>[;<bot>]`. invite/kick go through the same checks as
		// the PM verbs ginvite/gkick (leader or vice-leader, the bot's guild, busy); list shows the guild's bots.
		const auto parts = splitSemi(args);
		const auto sp = parts.empty() || parts[0].empty() ? nullptr : g_game().getPlayerByName(parts[0]);
		if (!sp || sp->isBotPlayer()) {
			return "usage: guilds playercmd <real player online>;<invite|kick|list>[;<bot name>]";
		}
		const std::string verb = parts.size() > 1 ? asLowerCaseString(parts[1]) : std::string();
		const std::string botArg = parts.size() > 2 ? parts[2] : std::string();
		const std::string usage = "Usage: /botguild invite <bot name>  |  /botguild kick <bot name>  |  /botguild list";
		if (verb != "invite" && verb != "kick" && verb != "list") {
			return usage;
		}
		const int64_t now = OTSYS_TIME();
		auto& last = s_gpCmdLast[sp->getGUID()];
		if (last != 0 && now - last < GP_CMD_GAP_MS) {
			botlog::debug("[GUILD_PLAYER] cmd {} from='{}' bot='{}' result=refused:rate", verb, sp->getName(), botArg);
			return "Slow down a little.";
		}
		last = now;
		if (s_gpCmdLast.size() > 4096) {
			std::erase_if(s_gpCmdLast, [now](const auto& kv) { return now - kv.second > GP_CMD_GAP_MS; });
			s_gpCmdLast[sp->getGUID()] = now;
		}
		if (verb == "list") {
			const auto g = sp->getGuild();
			if (!g) {
				botlog::debug("[GUILD_PLAYER] cmd list from='{}' result=refused:no_guild", sp->getName());
				return "You're not in a guild.";
			}
			std::string names;
			uint32_t n = 0;
			for (const auto& [guid, gid] : g_botPlayerGuildOfBot) {
				if (gid != g->getId()) {
					continue;
				}
				const auto bs = getBotState(guid);
				const auto bp = resolveBotPlayer(guid);
				names += fmt::format("{}{}{}", names.empty() ? "" : ", ", bs ? bs->name : std::to_string(guid),
					bp ? fmt::format(" (lv{})", bp->getLevel()) : std::string());
				++n;
			}
			botlog::debug("[GUILD_PLAYER] cmd list from='{}' guild='{}' bots={} result=ok", sp->getName(), g->getName(), n);
			return fmt::format("{}: {} bot member(s){}{} (max {}). {}", g->getName(), n, n ? ": " : "", names,
				gpCfg(BOT_GUILD_PLAYERS_MAX_BOTS, 1, 100), gpOn_ ? "Bots are taking invites." : "Bots are not taking invites right now.");
		}
		if (botArg.empty()) {
			return usage;
		}
		BotState* b = findBot(botArg);
		if (!b) {
			// a bot name may be typed with '_' for spaces, as in the @address of the PM verbs
			std::string spaced = botArg;
			std::replace(spaced.begin(), spaced.end(), '_', ' ');
			b = findBot(spaced);
		}
		if (!b) {
			botlog::debug("[GUILD_PLAYER] cmd {} from='{}' bot='{}' result=refused:no_bot", verb, sp->getName(), botArg);
			return fmt::format("There is no bot player named '{}'.", botArg);
		}
		const Skulls_t sk = sp->getSkull();
		std::string result;
		std::string reply;
		if (sk == SKULL_RED || sk == SKULL_BLACK) {
			result = "refused:skull"; // the PM verbs' rule (bot_verb.cpp)
			reply = "I don't deal with murderers.";
		} else {
			reply = guildPlayerVerb(*b, resolveBotPlayer(b->guid), sp, verb == "invite" ? "ginvite" : "gkick", result);
		}
		botlog::debug("[GUILD_PLAYER] cmd {} from='{}' bot='{}' result={} reply='{}'", verb, sp->getName(), b->name, result, reply);
		return fmt::format("{}: {}", b->name, reply);
	}
	if (!gpOn_ && sub != "playerpoll") {
		return "[GUILD_PLAYER] switch is off (/cavebot guilds players on)";
	}
	if (sub == "playerinvite") {
		// stands in for the website: `playerinvite <guild name>;<bot name>`
		const auto parts = splitSemi(args);
		if (parts.size() < 2 || parts[0].empty() || parts[1].empty()) {
			return "usage: guilds playerinvite <guild name>;<bot name>";
		}
		BotState* b = findBot(parts[1]);
		if (!b) {
			return fmt::format("no registered bot named '{}'", parts[1]);
		}
		GpOp op;
		op.kind = GpOpKind::INVITE;
		op.botGuid = b->guid;
		op.guildName = parts[0];
		gpQueue_.push_back(op);
		botlog::debug("[GUILD_PLAYER] hook playerinvite guild='{}' bot='{}' -> invite row queued (as the website writes it)", parts[0], b->name);
		return fmt::format("invite of '{}' to '{}' queued; the decision follows from the next read ([GUILD_PLAYER] invite ...)", b->name, parts[0]);
	}
	if (sub == "playerkick") {
		BotState* b = findBot(args);
		if (!b) {
			return "usage: guilds playerkick <bot name> (a registered bot in a player guild)";
		}
		const auto it = g_botPlayerGuildOfBot.find(b->guid);
		if (it == g_botPlayerGuildOfBot.end()) {
			return fmt::format("'{}' is in no player guild (as of the last read)", b->name);
		}
		GpOp op;
		op.kind = GpOpKind::LEAVE;
		op.botGuid = b->guid;
		op.guildId = it->second;
		op.reason = "admin";
		gpQueue_.push_back(op);
		gpLeaveReason_[b->guid] = "admin";
		return fmt::format("leave of '{}' from guild {} queued", b->name, it->second);
	}
	if (sub == "playerpoll") {
		gpPollNow_ = true;
		return gpOn_ ? "read queued" : "switch is off: nothing is read";
	}
	if (sub == "playersay") {
		const auto parts = splitSemi(args);
		BotState* b = parts.empty() ? nullptr : findBot(parts[0]);
		if (!b) {
			return "usage: guilds playersay <bot name>[;<kind: ambient|greet|join|bye|name|reply:<id>>]";
		}
		const auto it = g_botPlayerGuildOfBot.find(b->guid);
		if (it == g_botPlayerGuildOfBot.end()) {
			return fmt::format("'{}' is in no player guild (as of the last read)", b->name);
		}
		const std::string kind = parts.size() > 1 && !parts[1].empty() ? parts[1] : "ambient";
		if (!queueGuildPlayerLine(it->second, b->guid, kind, "", 0, true)) {
			return fmt::format("no line queued (kind '{}' has no lines, or the talk file is missing)", kind);
		}
		return fmt::format("line of kind '{}' queued for '{}' (see [GUILD_PLAYER] say ... listeners=)", kind, b->name);
	}
	if (sub == "playerhear") {
		const auto parts = splitSemi(args);
		if (parts.size() < 2) {
			return "usage: guilds playerhear <player name>;<text>";
		}
		const auto sp = g_game().getPlayerByName(parts[0]);
		if (!sp) {
			return fmt::format("player '{}' is not online", parts[0]);
		}
		return onGuildChannelSay(sp->getID(), parts[1], true);
	}
	return "usage: guilds players [on|off|status] | playerinvite <guild>;<bot> | playerkick <bot> | playerpoll | "
	       "playersay <bot>[;<kind>] | playerhear <player>;<text> | playercmd <player>;<invite|kick|list>[;<bot>]";
}
