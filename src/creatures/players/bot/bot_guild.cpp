/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_guild.cpp — #78 bot guilds on the real guild tables, #79 alliances as PvP and party sides.
//
// Flow (all on the dispatcher, never a query here):
//   loadHuntData -> loadGuildCsv (data/bot/authored/bot_guilds.csv) -> startGuildReconcile:
//     g_botGuildStore().request(acct, {})          READ: a snapshot of the guild tables
//   tickGuilds polls takeResult every 250 ms:
//     READING  -> botguild::plan + statements; none -> APPLYING; else request(acct, statements)
//     WRITING  -> one transaction on the bot-DB worker, then a fresh snapshot; re-plan it (residual,
//                 0 expected) -> APPLYING. Rolled back by MySQL 1213/1205 -> RETRY_WAIT (back-off)
//                 -> READING again (a fresh plan), up to GUILD_MAX_ATTEMPTS writes; any other error,
//                 or the last attempt -> APPLYING the unchanged tables, status "failed (<reason>)"
//     APPLYING -> the Guild objects are built, then a few bot Players per tick get their guild/rank
//                 in memory (setGuild refreshes PvP marks for every viewer, so it is paced) -> DONE
// Bots that load later read guild_membership through the stock IOLoginData path; registerBot also
// applies the reconciled guild to a Player at once. The store is in the executable and is polled, so
// a /cavebot reload in the middle leaves no engine code queued anywhere.
//
// Design credit: bot guilds on the real tables with an alliance key are the Deletera server's design
// (OTX 15.25 fork, research 02_OTX_FORK_DELTA.md item 1). No code was taken from it.
//
// Telemetry: [GUILD] reconcile|reconcile attempt=|verify|applied|skip|FAILED, [GUILD_SIDE] (rate-limited, non-neutral only).
// Admin: /cavebot guilds [rel <botA>;<botB>].
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

#include "creatures/players/grouping/guild.hpp"

#include <sstream>

namespace {
	constexpr int64_t GUILD_POLL_MS = 250;
	constexpr int64_t GUILD_JOB_TIMEOUT_MS = 180000;
	// A write rolled back by a deadlock (1213) or a lock wait timeout (1205) is re-planned from a fresh
	// snapshot and re-run, up to GUILD_MAX_ATTEMPTS writes, after these back-offs (+0-1 s jitter).
	constexpr uint32_t GUILD_MAX_ATTEMPTS = 4;
	constexpr std::array<int64_t, GUILD_MAX_ATTEMPTS - 1> GUILD_RETRY_BACKOFF_MS { 2000, 5000, 12000 };

	bool guildRetryableError(uint32_t code) {
		return code == 1213 /* ER_LOCK_DEADLOCK */ || code == 1205 /* ER_LOCK_WAIT_TIMEOUT */;
	}
	constexpr size_t GUILD_APPLY_PER_TICK = 8;
	constexpr int64_t GUILD_SIDE_LOG_MS = 30000;

	// Rate limit of [GUILD_SIDE]: one line per (bot, other, site) per 30 s.
	std::unordered_map<uint64_t, int64_t> s_guildSideLogMs;

	// #435 [GUILD_ONLINE] 60 s counters: add / remove = list changes made by botGuildOnlineSync at the
	// lifecycle sites, dup = duplicate entries collapsed, stale = listed bot Players no longer in the game
	// (audit), drift = fixes the audit had to make (0 expected: every site already synced), readd = a Guild
	// the stock removeMember had dropped from g_game's map, put back (0 expected with the guild.cpp guard).
	struct GuildOnline60s {
		uint32_t add = 0, remove = 0, dup = 0, stale = 0, drift = 0, readd = 0;
	};
	GuildOnline60s s_guildOnline60s;
	constexpr int64_t GUILD_ONLINE_AUDIT_MS = 60000;
	int64_t s_guildOnlineAuditMs = 0;
	// Sites that changed the list, for the 60 s line (site -> count). A handful of fixed literals.
	std::map<std::string, uint32_t> s_guildOnlineSites60s;

	// How often `player` is on `guild`'s online list (getMembersOnline copies the list: a few dozen at most).
	size_t guildListedCount(const std::shared_ptr<Guild>& guild, const std::shared_ptr<Player>& player) {
		size_t n = 0;
		for (const auto& m : guild->getMembersOnline()) {
			if (m == player) {
				++n;
			}
		}
		return n;
	}

	// Guild::removeMember drops the Guild from g_game's map when its list empties (and saves it
	// synchronously). guild.cpp skips that for a bot since #435; this only catches a build without it, so
	// the next IOLoginData load of a member finds THIS object instead of loading a second one.
	void keepGuildRegistered(const std::shared_ptr<Guild>& guild) {
		if (guild && !g_game().getGuild(guild->getId())) {
			g_game().addGuild(guild);
			s_guildOnline60s.readd++;
		}
	}

	uint32_t guildBotAccount() {
		return static_cast<uint32_t>(g_configManager().getNumber(BOT_HOUSE_ACCOUNT_ID));
	}

	// Guild and rank names: letters, space, apostrophe, hyphen; no leading/trailing/double space.
	bool plainName(const std::string& s, size_t minLen, size_t maxLen) {
		if (s.size() < minLen || s.size() > maxLen || s.front() == ' ' || s.back() == ' ') {
			return false;
		}
		char prev = 0;
		for (char c : s) {
			const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == ' ' || c == '\'' || c == '-';
			if (!ok || (c == ' ' && prev == ' ')) {
				return false;
			}
			prev = c;
		}
		return true;
	}

	std::vector<std::string> splitBar(const std::string& s) {
		std::vector<std::string> out;
		std::string cur;
		for (char c : s) {
			if (c == '|') {
				out.push_back(botCsvTrim(cur));
				cur.clear();
			} else {
				cur += c;
			}
		}
		if (!botCsvTrim(cur).empty() || !out.empty()) {
			out.push_back(botCsvTrim(cur));
		}
		return out;
	}

	uint32_t guildIdOfPlayer(const std::shared_ptr<Player>& p) {
		if (!p) {
			return 0;
		}
		if (p->isBotPlayer()) {
			return botSideGuildOf(p->getGUID()); // #81: its bot guild, else its player guild
		}
		const auto g = p->getGuild();
		return g ? g->getId() : 0;
	}

	botguild::Relation relationOfGuilds(uint32_t ga, uint32_t gb) {
		const auto a = g_botGuildSides.find(ga);
		const auto b = g_botGuildSides.find(gb);
		static const std::string kNone;
		return botguild::relation(ga, a != g_botGuildSides.end(), a != g_botGuildSides.end() ? a->second.alliance : kNone,
			gb, b != g_botGuildSides.end(), b != g_botGuildSides.end() ? b->second.alliance : kNone);
	}

	// true = log now (and remember it)
	bool guildSideLogDue(uint32_t botGuid, uint32_t otherId, const char* site) {
		const int64_t now = OTSYS_TIME();
		const uint64_t key = (static_cast<uint64_t>(botGuid) << 32 ^ otherId) * 1099511628211ULL
			^ std::hash<std::string_view> {}(site);
		if (s_guildSideLogMs.size() > 4096) {
			s_guildSideLogMs.clear();
		}
		auto& last = s_guildSideLogMs[key];
		if (last != 0 && now - last < GUILD_SIDE_LOG_MS) {
			return false;
		}
		last = now;
		return true;
	}
} // namespace

botguild::Relation botGuildRelation(const std::shared_ptr<Player>& a, const std::shared_ptr<Player>& b) {
	if (!botGuildSidesActive() || !a || !b) {
		return botguild::Relation::NEUTRAL;
	}
	return relationOfGuilds(guildIdOfPlayer(a), guildIdOfPlayer(b));
}

botguild::Relation botGuildRelation(uint32_t guidA, uint32_t guidB) {
	if (!botGuildSidesActive()) {
		return botguild::Relation::NEUTRAL;
	}
	return relationOfGuilds(botSideGuildOf(guidA), botSideGuildOf(guidB));
}

// ============================================================================
// #79 sides at the decision sites
// ============================================================================

bool BotEngine::guildPvpRefused(const BotState& bot, const std::shared_ptr<Player>& other, const char* site) {
	if (!botGuildSidesActive() || !other) {
		return false;
	}
	const auto otherGuild = guildIdOfPlayer(other);
	const auto rel = relationOfGuilds(botSideGuildOf(bot.guid), otherGuild);
	if (rel == botguild::Relation::NEUTRAL) {
		return false;
	}
	const bool refuse = rel == botguild::Relation::ALLY;
	if (guildSideLogDue(bot.guid, other->getGUID(), site)) {
		botlog::debug("[GUILD_SIDE] site={} bot='{}' other='{}' rel={} -> {}", site, bot.name, other->getName(),
			botguild::relationName(rel), refuse ? "refuse" : "allow");
	}
	return refuse;
}

bool BotEngine::guildPartyRefused(const BotState& bot, uint32_t otherGuid, const std::shared_ptr<Player>& other, const char* site) {
	if (!botGuildSidesActive()) {
		return false;
	}
	const uint32_t ga = botSideGuildOf(bot.guid);
	uint32_t gb = 0;
	std::string otherName;
	if (other) {
		gb = guildIdOfPlayer(other);
		otherName = other->getName();
		otherGuid = other->getGUID();
	} else {
		gb = botSideGuildOf(otherGuid);
		const auto bi = guidToIndex_.find(otherGuid);
		otherName = bi != guidToIndex_.end() ? bots_[bi->second].name : std::to_string(otherGuid);
	}
	const auto rel = relationOfGuilds(ga, gb);
	if (rel == botguild::Relation::NEUTRAL) {
		return false;
	}
	const bool refuse = rel == botguild::Relation::ENEMY;
	if (guildSideLogDue(bot.guid, otherGuid, site)) {
		botlog::debug("[GUILD_SIDE] site={} bot='{}' other='{}' rel={} -> {}", site, bot.name, otherName,
			botguild::relationName(rel), refuse ? "refuse" : "allow");
	}
	return refuse;
}

// ============================================================================
// #78 CSV
// ============================================================================

void BotEngine::loadGuildCsv() {
	guildSpecs_.clear();
	assistOn_ = g_configManager().getBoolean(BOT_GUILD_ASSIST_ENABLE); // #80: the runtime switch starts here
	assistPlayersOn_ = true; // #452: player guilds take part (runtime `guilds assist players off`)
	loadGuildPlayers(); // #81: player guilds opting in (independent of botGuildsEnable)
	if (!g_configManager().getBoolean(BOT_GUILDS_ENABLE)) {
		guildStatus_ = "off (botGuildsEnable = false)";
		return;
	}
	const std::string path = std::string(BOT_AUTHORED_DIR) + "/bot_guilds.csv";
	if (!std::filesystem::exists(path)) {
		guildStatus_ = "off (no bot_guilds.csv)";
		botlog::warn("[GUILD] botGuildsEnable is on but {} is missing; no bot guilds", path);
		return;
	}
	std::vector<botguild::Spec> specs;
	try {
		const auto t = BotCsvTable::load(path, { "enabled", "name", "alliance", "max_members" },
			{ "rank_leader", "rank_vice", "rank_member", "vice_count", "towns", "min_level", "max_level", "vocations", "motd", "note" });
		std::unordered_set<std::string> names;
		for (size_t r = 0; r < t.rowCount(); ++r) {
			if (t.getInt(r, "enabled", 0, 1) == 0) {
				continue;
			}
			botguild::Spec s;
			s.line = t.sourceLine(r);
			s.name = botCsvTrim(t.raw(r, "name"));
			if (!plainName(s.name, 3, 29)) {
				t.fail(r, "name", "guild name must be 3-29 letters, spaces, ' or -");
			}
			if (!names.insert(botguild::lower(s.name)).second) {
				t.fail(r, "name", "duplicate guild name");
			}
			s.alliance = botCsvLower(botCsvTrim(t.raw(r, "alliance")));
			for (char c : s.alliance) {
				if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
					t.fail(r, "alliance", "alliance key must be [a-z0-9_] (or empty)");
				}
			}
			const std::array<std::pair<const char*, const char*>, 3> ranks { { { "rank_member", "Member" }, { "rank_vice", "Vice-Leader" }, { "rank_leader", "The Leader" } } };
			for (uint32_t lv = 1; lv <= 3; ++lv) {
				std::string rn = botCsvTrim(t.raw(r, ranks[lv - 1].first));
				if (rn.empty()) {
					rn = ranks[lv - 1].second;
				}
				if (!plainName(rn, 1, 29)) {
					t.fail(r, ranks[lv - 1].first, "rank name must be 1-29 letters, spaces, ' or -");
				}
				s.rankName[lv] = rn;
			}
			s.maxMembers = static_cast<uint32_t>(t.getInt(r, "max_members", 1, 500));
			s.viceCount = static_cast<uint32_t>(t.getIntOr(r, "vice_count", 0, 20, 2));
			if (s.viceCount >= s.maxMembers) {
				t.fail(r, "vice_count", "vice_count must be below max_members");
			}
			s.minLevel = static_cast<uint32_t>(t.getIntOr(r, "min_level", 0, 5000, 0));
			s.maxLevel = static_cast<uint32_t>(t.getIntOr(r, "max_level", 0, 5000, 0));
			if (s.maxLevel != 0 && s.maxLevel < s.minLevel) {
				t.fail(r, "max_level", "max_level below min_level");
			}
			for (const auto& tok : splitBar(t.raw(r, "towns"))) {
				if (tok.empty() || tok.find_first_not_of("0123456789") != std::string::npos || tok.size() > 5) {
					t.fail(r, "towns", "towns is a '|' list of town ids");
				}
				s.towns.push_back(static_cast<uint32_t>(std::stoul(tok)));
			}
			for (const auto& tok : splitBar(botCsvLower(t.raw(r, "vocations")))) {
				if (tok == "sorcerer") s.vocMask |= botguild::VOC_SORCERER;
				else if (tok == "druid") s.vocMask |= botguild::VOC_DRUID;
				else if (tok == "paladin") s.vocMask |= botguild::VOC_PALADIN;
				else if (tok == "knight") s.vocMask |= botguild::VOC_KNIGHT;
				else if (tok == "monk") s.vocMask |= botguild::VOC_MONK;
				else t.fail(r, "vocations", "vocations is a '|' list of sorcerer, druid, paladin, knight, monk");
			}
			s.motd = t.raw(r, "motd");
			if (s.motd.size() > 255) {
				t.fail(r, "motd", "motd is at most 255 bytes");
			}
			specs.push_back(std::move(s));
		}
	} catch (const BotCsvError& e) {
		// Optional feature: a bad file turns GUILDS off for this engine, it does not poison the
		// engine like the hunt data does. Fix the file and /cavebot reload.
		guildStatus_ = "off (bot_guilds.csv load failed)";
		botlog::error("[GUILD] FAILED bot_guilds.csv: {} -- no guild reconcile and no sides this engine", e.format());
		return;
	}
	guildSpecs_ = std::move(specs);
	guildStatus_ = fmt::format("loaded {} guild(s)", guildSpecs_.size());
}

// ============================================================================
// #78 reconcile
// ============================================================================

void BotEngine::startGuildReconcile() {
	g_botGuildSides.clear();
	g_botGuildOfBot.clear();
	if (guildSpecs_.empty()) {
		guildPhase_ = GuildPhase::OFF;
		return;
	}
	guildStartMs_ = OTSYS_TIME();
	guildJobStartMs_ = guildStartMs_;
	guildNextPollMs_ = guildStartMs_ + GUILD_POLL_MS;
	guildAttempt_ = 0;
	guildRetryAtMs_ = 0;
	guildFailReason_.clear();
	guildTicket_ = g_botGuildStore().request(guildBotAccount(), {});
	guildPhase_ = GuildPhase::READING;
	guildStatus_ = "reading";
	botlog::debug("[GUILD] reconcile start specs={} account={} (async, bot-DB worker)", guildSpecs_.size(), guildBotAccount());
}

void BotEngine::tickGuilds(int64_t nowMs) {
	auditGuildOnline(nowMs); // #435
	if (guildPhase_ == GuildPhase::APPLYING) {
		size_t n = 0;
		while (!guildApplyQueue_.empty() && n < GUILD_APPLY_PER_TICK) {
			const uint32_t guid = guildApplyQueue_.back();
			guildApplyQueue_.pop_back();
			if (auto p = resolveBotPlayer(guid)) {
				applyBotGuild(p);
				++n;
			}
		}
		if (guildApplyQueue_.empty()) {
			// DONE either way: the maps hold what the DB holds, so registerBot keeps applying them.
			guildPhase_ = GuildPhase::DONE;
			guildStatus_ = guildFailReason_.empty() ? std::string("done") : "failed (" + guildFailReason_ + ")";
			botlog::debug("[GUILD] applied players={} guilds={} members={} ms={} status={}", guildApplied_, g_botGuildSides.size(),
				g_botGuildOfBot.size(), nowMs - guildStartMs_, guildStatus_);
		}
		return;
	}
	if (guildPhase_ == GuildPhase::RETRY_WAIT) {
		if (nowMs >= guildRetryAtMs_) {
			// Re-read: the retry plans from the tables as they are now (the batch was rolled back whole).
			guildJobStartMs_ = nowMs;
			guildNextPollMs_ = nowMs + GUILD_POLL_MS;
			guildTicket_ = g_botGuildStore().request(guildBotAccount(), {});
			guildPhase_ = GuildPhase::READING;
			guildStatus_ = fmt::format("reading (retry {}/{})", guildAttempt_ + 1, GUILD_MAX_ATTEMPTS);
		}
		return;
	}
	if (guildPhase_ != GuildPhase::READING && guildPhase_ != GuildPhase::WRITING) {
		return;
	}
	if (nowMs < guildNextPollMs_) {
		return;
	}
	guildNextPollMs_ = nowMs + GUILD_POLL_MS;
	BotGuildStore::Result res;
	if (!g_botGuildStore().takeResult(guildTicket_, res)) {
		if (nowMs - guildJobStartMs_ > GUILD_JOB_TIMEOUT_MS) {
			guildPhase_ = GuildPhase::FAILED;
			guildFailReason_ = fmt::format("timeout: no answer from the bot-DB worker in {} s", GUILD_JOB_TIMEOUT_MS / 1000);
			guildStatus_ = "failed (" + guildFailReason_ + ")";
			botlog::error("[GUILD] FAILED reconcile: {}; guilds off this engine", guildFailReason_);
		}
		return;
	}
	if (!res.snapshot.ok) {
		guildPhase_ = GuildPhase::FAILED;
		guildFailReason_ = res.snapshot.error;
		guildStatus_ = "failed (" + guildFailReason_ + ")";
		botlog::error("[GUILD] FAILED reconcile: {}; guilds off this engine", res.snapshot.error);
		return;
	}

	const uint32_t acct = guildBotAccount();
	const botguild::Plan plan = botguild::plan(guildSpecs_, res.snapshot);
	if (guildPhase_ == GuildPhase::READING) {
		for (const auto& gp : plan.guilds) {
			if (gp.skip) {
				const auto& s = guildSpecs_[gp.spec];
				botlog::warn("[GUILD] skip guild='{}' line={} reason={}{}", s.name, s.line, gp.skipReason,
					gp.skipReason == "player_owned" ? " (a player owns a guild of that name; it is never touched)" : "");
			}
		}
		auto stmts = botguild::statements(plan, guildSpecs_, botcompat::worldId());
		if (!stmts.empty()) {
			++guildAttempt_;
			guildStatus_ = fmt::format("writing {} statement(s), attempt {}/{}", stmts.size(), guildAttempt_, GUILD_MAX_ATTEMPTS);
			botlog::debug("[GUILD] reconcile plan guilds={} create={} members={} changes={} meta={} skipped={} foreign={} statements={} attempt={}",
				guildSpecs_.size(), plan.created, plan.members, plan.changes.size(), plan.metaChanges, plan.skippedGuilds,
				plan.foreignBots, stmts.size(), guildAttempt_);
			guildPlanCreated_ = plan.created;
			guildPlanChanged_ = plan.changed();
			guildJobStartMs_ = nowMs;
			guildTicket_ = g_botGuildStore().request(acct, std::move(stmts));
			guildPhase_ = GuildPhase::WRITING;
			return;
		}
		// Nothing to write: the idempotent second boot.
		botlog::debug("[GUILD] reconcile guilds={} created=0 members={} changed=0 skipped={} foreign={} statements=0 dbMs={}",
			guildSpecs_.size(), plan.members, plan.skippedGuilds, plan.foreignBots, res.dbUs / 1000);
	} else {
		// WRITING done. `plan` is the RE-plan of the after-snapshot: its change count is the residual.
		if (!res.committed) {
			const bool retry = guildRetryableError(res.errorCode) && guildAttempt_ < GUILD_MAX_ATTEMPTS;
			if (retry) {
				const int64_t delay = GUILD_RETRY_BACKOFF_MS[guildAttempt_ - 1] + uniform_random(0, 1000);
				guildRetryAtMs_ = nowMs + delay;
				guildPhase_ = GuildPhase::RETRY_WAIT;
				guildStatus_ = fmt::format("retrying (attempt {}/{} err={}, next in {} ms)", guildAttempt_, GUILD_MAX_ATTEMPTS,
					res.errorCode, delay);
				botlog::warn("[GUILD] reconcile attempt={}/{} err={} statement={}/{} rolled back (the DB is as before): {} -> retry in {} ms",
					guildAttempt_, GUILD_MAX_ATTEMPTS, res.errorCode, res.failedAt, res.statements, res.errorText, delay);
				return;
			}
			guildFailReason_ = fmt::format("err={} at statement {}/{} after {} attempt(s): {}", res.errorCode, res.failedAt,
				res.statements, guildAttempt_, res.errorText.empty() ? std::string("unknown error") : res.errorText);
			botlog::warn("[GUILD] reconcile attempt={}/{} err={} statement={}/{} rolled back (the DB is as before): {} -> {}",
				guildAttempt_, GUILD_MAX_ATTEMPTS, res.errorCode, res.failedAt, res.statements, res.errorText,
				guildRetryableError(res.errorCode) ? "no attempts left" : "not retryable");
			botlog::error("[GUILD] FAILED reconcile: {}; the transaction was rolled back (the DB is as before); applying the "
				"unchanged tables", guildFailReason_);
		} else {
			botlog::debug("[GUILD] reconcile guilds={} created={} members={} changed={} skipped={} foreign={} statements={} attempt={} dbMs={}",
				guildSpecs_.size(), guildPlanCreated_, plan.members, guildPlanChanged_, plan.skippedGuilds, plan.foreignBots,
				res.statements, guildAttempt_, res.dbUs / 1000);
			botlog::debug("[GUILD] verify residual={} (0 expected: a second plan over the written tables changes nothing)",
				plan.changed());
		}
	}

	// ---- adopt the snapshot: sides, membership, Guild objects; then pace the Player updates ----
	guildSnap_ = std::move(res.snapshot);
	g_botGuildSides.clear();
	g_botGuildOfBot.clear();
	guildRankOfBot_.clear();
	std::unordered_map<std::string, const botguild::Spec*> specByName;
	for (const auto& s : guildSpecs_) {
		specByName[botguild::lower(s.name)] = &s;
	}
	for (const auto& g : guildSnap_.guilds) {
		const auto it = specByName.find(botguild::lower(g.name));
		if (it != specByName.end() && g.ownerIsBot) {
			g_botGuildSides[g.id] = BotGuildSide { g.name, it->second->alliance };
		}
	}
	std::unordered_map<uint32_t, uint32_t> memberCount;
	for (const auto& m : guildSnap_.members) {
		if (g_botGuildSides.count(m.guildId)) {
			g_botGuildOfBot[m.playerId] = m.guildId;
			guildRankOfBot_[m.playerId] = m.rankId;
			memberCount[m.guildId]++;
		}
	}
	for (const auto& [gid, side] : g_botGuildSides) {
		auto guild = g_game().getGuild(gid);
		if (!guild) {
			guild = botHostMakeGuild(gid, side.name);
			g_game().addGuild(guild);
		}
		for (const auto& r : guildSnap_.ranks) {
			if (r.guildId != gid) {
				continue;
			}
			if (const auto rk = guild->getRankById(r.id)) {
				rk->name = r.name;
			} else {
				guild->addRank(r.id, r.name, static_cast<uint8_t>(r.level));
			}
		}
		for (const auto& g : guildSnap_.guilds) {
			if (g.id == gid) {
				botcompat::setGuildMotd(guild, g.motd);
				break;
			}
		}
		guild->setMemberCount(memberCount[gid]);
	}
	guildApplyQueue_.clear();
	for (const auto& b : bots_) {
		if (!b.resident) {
			guildApplyQueue_.push_back(b.guid);
		}
	}
	for (const auto& [guid, _] : hibernationPool_) {
		if (guidToIndex_.count(guid) == 0) {
			guildApplyQueue_.push_back(guid);
		}
	}
	guildApplied_ = 0;
	guildPhase_ = GuildPhase::APPLYING;
	guildStatus_ = "applying";
}

int botGuildOnlineSync(const std::shared_ptr<Player>& player, const char* site) {
	if (!player || !player->isBotPlayer()) {
		return 0;
	}
	const auto guild = player->getGuild();
	if (!guild) {
		return 0;
	}
	const bool online = g_game().getPlayerByID(player->getID()) == player;
	const size_t listed = guildListedCount(guild, player);
	if ((online && listed == 1) || (!online && listed == 0)) {
		return 0;
	}
	int result = 0;
	if (listed > 0) {
		// Off the list (offline), or a duplicate to collapse (std::list::remove takes every copy).
		guild->removeMember(player);
		keepGuildRegistered(guild);
		if (listed > 1) {
			s_guildOnline60s.dup++;
			botlog::debug("[GUILD_ONLINE] dup bot='{}' guild='{}' listed={} site={} (collapsed)", player->getName(),
				guild->getName(), listed, site);
		}
		if (!online) {
			s_guildOnline60s.remove++;
			result = -1;
		}
	}
	if (online) {
		guild->addMember(player);
		if (listed == 0) {
			s_guildOnline60s.add++;
			result = 1;
		}
	}
	if (result != 0) {
		s_guildOnlineSites60s[site]++;
	}
	return result;
}

void BotEngine::auditGuildOnline(int64_t nowMs) {
	if (nowMs < s_guildOnlineAuditMs) {
		return;
	}
	const bool first = s_guildOnlineAuditMs == 0;
	s_guildOnlineAuditMs = nowMs + GUILD_ONLINE_AUDIT_MS;
	if (first || !botGuildSidesActive()) {
		return; // first call only arms the timer; no managed guild and no bot in a player guild, nothing to report
	}
	// 1. Every bot Player the engine holds: awake (or registered and in the world) and pooled.
	const auto fix = [](const std::shared_ptr<Player>& p) {
		if (p && botGuildOnlineSync(p, "audit") != 0) {
			s_guildOnline60s.drift++;
		}
	};
	for (const auto& b : bots_) {
		std::shared_ptr<Player> p = b.getPlayer();
		if (!p) {
			if (const auto it = hibernationPool_.find(b.guid); it != hibernationPool_.end()) {
				p = it->second;
			}
		}
		fix(p);
	}
	// 2. Listed bot Players nothing holds any more (a deactivated or re-materialised Player): stale.
	uint32_t listedBots = 0, listedAll = 0, guilds = 0;
	std::set<uint32_t> auditIds; // #81: the player guilds with a bot member too
	for (const auto& [gid, side] : g_botGuildSides) {
		auditIds.insert(gid);
	}
	for (const auto& [guid, gid] : g_botPlayerGuildOfBot) {
		auditIds.insert(gid);
	}
	for (const uint32_t gid : auditIds) {
		const auto guild = g_game().getGuild(gid);
		if (!guild) {
			continue;
		}
		guilds++;
		for (const auto& m : guild->getMembersOnline()) {
			listedAll++;
			if (!m || !m->isBotPlayer()) {
				continue;
			}
			if (g_game().getPlayerByID(m->getID()) != m || m->getGuild() != guild) {
				guild->removeMember(m);
				keepGuildRegistered(guild);
				s_guildOnline60s.stale++;
				s_guildOnline60s.drift++;
				botlog::debug("[GUILD_ONLINE] stale bot='{}' guild='{}' (listed but not in the game / not its guild): removed",
					m->getName(), guild->getName());
				continue;
			}
			listedBots++;
		}
	}
	std::string sites;
	for (const auto& [site, n] : s_guildOnlineSites60s) {
		sites += fmt::format("{}{}={}", sites.empty() ? "" : ",", site, n);
	}
	// Acceptance: drift=0 dup=0 stale=0 readd=0; listedBots = awake bots of the managed guilds.
	botlog::debug("[GUILD_ONLINE] 60s add={} remove={} dup={} stale={} drift={} readd={} guilds={} listed={} listedBots={} sites={}",
		s_guildOnline60s.add, s_guildOnline60s.remove, s_guildOnline60s.dup, s_guildOnline60s.stale, s_guildOnline60s.drift,
		s_guildOnline60s.readd, guilds, listedAll, listedBots, sites.empty() ? "-" : sites);
	s_guildOnline60s = {};
	s_guildOnlineSites60s.clear();
}

void BotEngine::applyBotGuild(const std::shared_ptr<Player>& player) {
	if (!player || g_botGuildSides.empty()) {
		return;
	}
	const uint32_t guid = player->getGUID();
	const auto cur = player->getGuild();
	const auto it = g_botGuildOfBot.find(guid);
	if (it == g_botGuildOfBot.end()) {
		// Not in a bot guild (any more): only a MANAGED guild is ever taken off a Player.
		if (cur && g_botGuildSides.count(cur->getId())) {
			player->setGuild(nullptr); // removeMember from the old guild (a no-op when it was not listed)
			keepGuildRegistered(cur);
			guildApplied_++;
		}
		return;
	}
	std::shared_ptr<Guild> guild = (cur && cur->getId() == it->second) ? cur : g_game().getGuild(it->second);
	if (!guild) {
		return;
	}
	if (cur != guild) {
		if (cur && !g_botGuildSides.count(cur->getId())) {
			return; // a Player in a guild we do not manage keeps it (cannot happen with a consistent DB)
		}
		player->setGuild(guild); // ranks of level 1 exist: the reconcile guarantees all three
		if (cur) {
			keepGuildRegistered(cur);
		}
	}
	// #435: setGuild lists the Player as online whatever its state (a pooled one too); fix that up.
	botGuildOnlineSync(player, "apply");
	const auto rid = guildRankOfBot_.find(guid);
	if (rid != guildRankOfBot_.end()) {
		const auto rank = guild->getRankById(rid->second);
		if (rank && player->getGuildRank() != rank) {
			player->setGuildRank(rank);
		}
	}
	guildApplied_++;
}

// ============================================================================
// /cavebot guilds [rel <botA>;<botB>]
// ============================================================================

std::string BotEngine::guildCommand(const std::string& args) {
	const std::string a = botCsvTrim(args);
	// #80 guild assist: `guilds assist [on|off|status]`, `guilds assisttest <victim>;<attacker>[;<ally>...]`.
	if (a.rfind("assisttest", 0) == 0) {
		return guildAssistTest(botCsvTrim(a.substr(10)));
	}
	if (a == "assist" || a.rfind("assist ", 0) == 0) {
		return guildAssistCommand(botCsvTrim(a.substr(6)));
	}
	// #81 player guilds: `guilds players [on|off|status]`, `guilds hear <playerId> <text>` (game.cpp hook),
	// test hooks `guilds playerinvite|playerkick|playerpoll|playersay|playerhear ...` (bot_guild_player.cpp).
	if (a == "players" || a.rfind("players ", 0) == 0) {
		return guildPlayersCommand("players", botCsvTrim(a.substr(7)));
	}
	if (a.rfind("hear ", 0) == 0) {
		return guildPlayersCommand("hear", a.substr(5));
	}
	if (a.rfind("player", 0) == 0) {
		const auto sp = a.find(' ');
		return guildPlayersCommand(a.substr(0, sp), sp == std::string::npos ? std::string() : botCsvTrim(a.substr(sp + 1)));
	}
	if (a.rfind("rel ", 0) == 0) {
		// Bot names contain spaces, so the two names are split on ';' (as gangtest does).
		const std::string rest = a.substr(4);
		const auto sep = rest.find(';');
		const std::string n1 = botCsvTrim(rest.substr(0, sep));
		const std::string n2 = sep == std::string::npos ? std::string() : botCsvTrim(rest.substr(sep + 1));
		auto find = [&](const std::string& n) -> uint32_t {
			for (const auto& b : bots_) {
				if (strcasecmp(b.name.c_str(), n.c_str()) == 0) {
					return b.guid;
				}
			}
			return 0;
		};
		const uint32_t g1 = find(n1), g2 = find(n2);
		if ((g1 == 0 || g2 == 0) && !n1.empty() && !n2.empty()) {
			// #81: one side may be an online real player (e.g. a guildmate of a bot in a player guild)
			const auto p1 = g1 != 0 ? resolveBotPlayer(g1) : g_game().getPlayerByName(n1);
			const auto p2 = g2 != 0 ? resolveBotPlayer(g2) : g_game().getPlayerByName(n2);
			if (p1 && p2 && (g1 != 0 || g2 != 0)) {
				auto pname = [](const std::shared_ptr<Player>& p) {
					const auto g = p->getGuild();
					return g ? fmt::format("{} [id {}]", g->getName(), g->getId()) : std::string("-");
				};
				return fmt::format("[GUILD] {} = {} | {} = {} | rel={}", p1->getName(), pname(p1), p2->getName(), pname(p2),
					botguild::relationName(botGuildRelation(p1, p2)));
			}
		}
		if (g1 == 0 || g2 == 0) {
			return "usage: guilds rel <botA>;<botB> (registered bots; one side may be an online player)";
		}
		auto gname = [this](uint32_t guid) -> std::string {
			const auto it = g_botGuildOfBot.find(guid);
			if (it == g_botGuildOfBot.end()) {
				// #81: a player guild
				const auto pt = g_botPlayerGuildOfBot.find(guid);
				if (pt != g_botPlayerGuildOfBot.end()) {
					const auto gi = gpGuilds_.find(pt->second);
					return fmt::format("{} [player guild]", gi != gpGuilds_.end() ? gi->second.name : std::to_string(pt->second));
				}
				return "-";
			}
			const auto& s = g_botGuildSides.at(it->second);
			return fmt::format("{} [{}]", s.name, s.alliance.empty() ? "-" : s.alliance);
		};
		return fmt::format("[GUILD] {} = {} | {} = {} | rel={}", n1, gname(g1), n2, gname(g2),
			botguild::relationName(botGuildRelation(g1, g2)));
	}
	std::string out = fmt::format("[GUILD] status={} specs={} managed={} members={} applied={} attempts={}\n", guildStatus_,
		guildSpecs_.size(), g_botGuildSides.size(), g_botGuildOfBot.size(), guildApplied_, guildAttempt_);
	std::unordered_map<uint32_t, uint32_t> count;
	for (const auto& [guid, gid] : g_botGuildOfBot) {
		count[gid]++;
	}
	for (const auto& [gid, s] : g_botGuildSides) {
		out += fmt::format("  id={} '{}' alliance={} members={}\n", gid, s.name, s.alliance.empty() ? "-" : s.alliance, count[gid]);
	}
	return out;
}
