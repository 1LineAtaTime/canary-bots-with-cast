/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_chat.cpp — bot chat subsystem (BOT_NAV_REALISM Phase 11 module split).
//
// First module carved out of the monolithic bot_engine.cpp, chosen because it
// has ZERO file-scope static dependencies (verified by scanning every `static`
// symbol in the engine against this region) — its state lives entirely in
// BotState fields and BotEngine members, both of which are shared automatically
// via bot_engine_impl.hpp. That makes it a pure code move with no state to
// reclassify, i.e. the safest possible first split.
//
// Contents: corpus loading, template rendering, the emitter, hibernated-bot
// chat, and the Phase-F keyword/PM reply pipeline.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

// The impl header carries the engine-wide file-scope helpers; this TU uses only a
// subset of them, so silence the unused-function noise that would otherwise appear.
#pragma GCC diagnostic ignored "-Wunused-function"

// ============================================================================
// #23 ASCII art: client limits + mood tags for the corpus "art" class
// ============================================================================
namespace {
	// Advance width in pixels of printable ASCII 32..126 in verdana-11px-rounded, the font OTClient
	// (Redemption 4.2, data/setup.otml `static-text`) draws speech bubbles with. Measured from
	// data/fonts/otfont/verdana-11px-rounded_cp1252.png the way BitmapFont::
	// calculateGlyphsWidthsAutomatically does (last non-transparent column), space-width 4, glyph
	// spacing 0. StaticText::compose wraps every bubble line at 275 px (wrapText(275)).
	constexpr std::array<uint8_t, 95> kBubbleGlyphPx = {
		4, 4, 7, 9, 8, 10, 10, 4, 6, 6, 9, 9, 4, 9, 4, 8, 8, 6, 8, 8, 8, 8, 8, 8, 8, 8, 4, 4, 9, 9, 9, 7,
		10, 9, 8, 8, 9, 8, 8, 9, 9, 6, 7, 8, 8, 10, 9, 9, 8, 9, 9, 8, 10, 9, 8, 10, 8, 8, 8, 6, 8, 6, 10,
		10, 4, 8, 8, 7, 8, 8, 7, 8, 8, 4, 6, 8, 4, 10, 8, 8, 8, 8, 7, 7, 7, 8, 8, 10, 8, 8, 7, 8, 4, 8, 9,
	};

	// Pixel width of one bubble line; also measured upper-cased (a yell is upper-cased before it is
	// said) and the wider of the two returned. Non-ASCII bytes count as the widest glyph.
	int32_t asciiBubblePx(const std::string& s) {
		int32_t lo = 0, up = 0;
		for (unsigned char ch : s) {
			auto w = [](unsigned char c) -> int32_t { return (c >= 32 && c <= 126) ? kBubbleGlyphPx[c - 32] : 10; };
			lo += w(ch);
			up += w(static_cast<unsigned char>(std::toupper(ch)));
		}
		return std::max(lo, up);
	}

	// Mood of an art line, for the reactive triggers: 3 rude (a raised middle finger ",,|,," and
	// its variants), 2 friendly (gratz / hugz / rock-on hands \,,/ \../ / cheering \o/), 1 a plain
	// face ((^.^), -.-, ...; not ">.<", which is the middle of ">>>>.<<<<" arrows), 0 anything else (banner fragments, keyboard mash: ambient only).
	uint8_t asciiMood(const std::string& s) {
		std::string low;
		for (char ch : s) low += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		auto has = [&](const char* n) { return low.find(n) != std::string::npos; };
		if (has(",,|,") || has(",|,,") || has(",,l,") || has(",l,,") || has(",,i,") || has(",,!,")
		    || has(",,v,") || has(".,|,.") || has(",|, ")) {
			return 3;
		}
		if (has("gratz") || has("grats") || has("hug") || has("\\,,/") || has("\\,,,/") || has("\\../")
		    || has("\\o/") || has("\\o.") || has("<3") || has("np!")) {
			return 2;
		}
		if (has("^.^") || has("^_^") || has("-.-") || has("-_-") || has("o.o") || has("o_o") || has("(^")
		    || has("('") || has("(*") || has("(-") || has("^^")) {
			return 1;
		}
		return 0;
	}

	// A real player's line that insults someone nearby (only DETECTED here, to draw a rude figure;
	// bots never say these words from this path). Word-bounded on the lowercased, padded line.
	bool asciiInsultText(const std::string& text) {
		std::string low = " ";
		for (char ch : text) {
			char c = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			if (c == '!' || c == '?' || c == '.' || c == ',' || c == ':' || c == ';') c = ' ';
			low += c;
		}
		low += ' ';
		static constexpr const char* kWords[] = {
			"noob", "n00b", "nub", "newb", "idiot", "stupid", "stfu", "loser", "moron", "dumb", "suck", "sucks",
			"bitch", "fu", "gtfo", "ugly", "lixo", "burro", "idiota", "pendejo", "kurwa", "noobs",
		};
		for (const char* w : kWords) {
			if (low.find(std::string(" ") + w + " ") != std::string::npos) return true;
		}
		return low.find(" fuck you ") != std::string::npos || low.find(" shut up ") != std::string::npos;
	}

	int64_t s_lastAsciiRefuseLogMs = 0;
}

// ============================================================================
// BOT_LIVENESS_PACK Phase C.2 + D: chat loader + emitter
// ============================================================================

void BotEngine::loadBotChatPhrases() {
	using json = nlohmann::json;
	chatCatalog_.clear();
	tradeCatalog_.clear();

	const std::string path = "data/bot_chat/phrases.json";
	std::ifstream file(path);
	if (!file.is_open()) {
		botlog::warn("[BotEngine] Bot chat phrases file not found at '{}' — chat disabled", path);
		return;
	}

	json doc;
	try {
		file >> doc;
	} catch (const json::parse_error& e) {
		botlog::error("[BotEngine] JSON parse error in '{}': {}", path, e.what());
		return;
	}

	// ---- v2 _meta.config -> chatCfg_ (hot-reloadable tunables) ----
	chatCfg_ = ChatCfg {};  // reset to defaults first so missing keys fall back
	if (doc.contains("_meta") && doc["_meta"].is_object()
	    && doc["_meta"].contains("config") && doc["_meta"]["config"].is_object()) {
		const auto& c = doc["_meta"]["config"];
		auto num = [&](const char* key, int32_t fallback) -> int32_t {
			return (c.contains(key) && c[key].is_number()) ? c[key].get<int32_t>() : fallback;
		};
		if (c.contains("worldChatMode") && c["worldChatMode"].is_string()) {
			const std::string mode = c["worldChatMode"].get<std::string>();
			chatCfg_.worldChatMode = (mode == "off") ? 0 : (mode == "channel") ? 2 : 1;
		}
		chatCfg_.banterSharePct = std::clamp(num("banterSharePct", chatCfg_.banterSharePct), 0, 100);
		chatCfg_.dedupWindowAdvertisingMs = num("dedupWindowAdvertisingMs", chatCfg_.dedupWindowAdvertisingMs);
		chatCfg_.dedupWindowBanterMs = num("dedupWindowBanterMs", chatCfg_.dedupWindowBanterMs);
		chatCfg_.playerThrottleMinMs = num("playerThrottleMinMs", chatCfg_.playerThrottleMinMs);
		chatCfg_.playerThrottleMaxMs = num("playerThrottleMaxMs", chatCfg_.playerThrottleMaxMs);
		chatCfg_.replyChancePct = std::clamp(num("replyChancePct", chatCfg_.replyChancePct), 0, 100);
		chatCfg_.pmReplyChancePct = std::clamp(num("pmReplyChancePct", chatCfg_.pmReplyChancePct), 0, 100);
		chatCfg_.replyDelayMinMs = num("replyDelayMinMs", chatCfg_.replyDelayMinMs);
		chatCfg_.replyDelayMaxMs = num("replyDelayMaxMs", chatCfg_.replyDelayMaxMs);
		chatCfg_.replyCooldownPerBotMs = num("replyCooldownPerBotMs", chatCfg_.replyCooldownPerBotMs);
		chatCfg_.convoOwnerWindowMs = std::max(0, num("convoOwnerWindowMs", chatCfg_.convoOwnerWindowMs));
		chatCfg_.convoExchangeCap = std::max(1, num("convoExchangeCap", chatCfg_.convoExchangeCap));
		chatCfg_.convoReplyChancePct = std::clamp(num("convoReplyChancePct", chatCfg_.convoReplyChancePct), 0, 100);
		chatCfg_.convoReplyCooldownMs = std::max(0, num("convoReplyCooldownMs", chatCfg_.convoReplyCooldownMs));
		chatCfg_.replyIntentGate = std::max(0, num("replyIntentGate", chatCfg_.replyIntentGate));
		chatCfg_.convoAntiRepeat = std::clamp(num("convoAntiRepeat", chatCfg_.convoAntiRepeat), 0, 20);
		// #23 ASCII art (see ChatCfg). asciiMaxPx is clamped to the client's 275 px bubble wrap.
		if (c.contains("asciiEnabled") && c["asciiEnabled"].is_boolean()) chatCfg_.asciiEnabled = c["asciiEnabled"].get<bool>();
		chatCfg_.asciiMaxPx = std::clamp(num("asciiMaxPx", chatCfg_.asciiMaxPx), 40, 275);
		chatCfg_.asciiObserverCooldownMinMs = std::max(0, num("asciiObserverCooldownMinMs", chatCfg_.asciiObserverCooldownMinMs));
		chatCfg_.asciiObserverCooldownMaxMs = std::max(chatCfg_.asciiObserverCooldownMinMs,
			num("asciiObserverCooldownMaxMs", chatCfg_.asciiObserverCooldownMaxMs));
		chatCfg_.asciiDedupWindowMs = std::max(0, num("asciiDedupWindowMs", chatCfg_.asciiDedupWindowMs));
		chatCfg_.asciiGreetPct = std::clamp(num("asciiGreetPct", chatCfg_.asciiGreetPct), 0, 100);
		chatCfg_.asciiThanksPct = std::clamp(num("asciiThanksPct", chatCfg_.asciiThanksPct), 0, 100);
		chatCfg_.asciiInsultPct = std::clamp(num("asciiInsultPct", chatCfg_.asciiInsultPct), 0, 100);
		chatCfg_.asciiDelayMinMs = std::max(0, num("asciiDelayMinMs", chatCfg_.asciiDelayMinMs));
		chatCfg_.asciiDelayMaxMs = std::max(chatCfg_.asciiDelayMinMs, num("asciiDelayMaxMs", chatCfg_.asciiDelayMaxMs));

		// BOT_PVP_REALISM tunables (same _meta.config block, hot-reloadable).
		pvpCfg_ = PvpCfg {};  // reset so missing keys fall back to defaults
		auto boolKey = [&](const char* key, bool fallback) -> bool {
			return (c.contains(key) && c[key].is_boolean()) ? c[key].get<bool>() : fallback;
		};
		pvpCfg_.enableReposition  = boolKey("pvpEnableReposition", pvpCfg_.enableReposition);
		pvpCfg_.enableDance       = boolKey("pvpEnableDance", pvpCfg_.enableDance);
		pvpCfg_.enableHaste       = boolKey("pvpEnableHaste", pvpCfg_.enableHaste);
		pvpCfg_.enableMagicWall   = boolKey("pvpEnableMagicWall", pvpCfg_.enableMagicWall);
		pvpCfg_.enablePzAwareFlee = boolKey("pvpEnablePzAwareFlee", pvpCfg_.enablePzAwareFlee);
		pvpCfg_.enableAoeBias     = boolKey("pvpEnableAoeBias", pvpCfg_.enableAoeBias);
		pvpCfg_.mageKeepDist     = std::clamp(num("pvpMageKeepDist", pvpCfg_.mageKeepDist), 1, 7);
		pvpCfg_.paladinKeepDist  = std::clamp(num("pvpPaladinKeepDist", pvpCfg_.paladinKeepDist), 1, 7);
		pvpCfg_.danceChancePct   = std::clamp(num("pvpDanceChancePct", pvpCfg_.danceChancePct), 0, 100);
		pvpCfg_.danceCooldownMs  = num("pvpDanceCooldownMs", pvpCfg_.danceCooldownMs);
		pvpCfg_.hasteHpPct       = std::clamp(num("pvpHasteHpPct", pvpCfg_.hasteHpPct), 0, 100);
		pvpCfg_.hasteCooldownMs  = num("pvpHasteCooldownMs", pvpCfg_.hasteCooldownMs);
		pvpCfg_.fleeHpPct        = std::clamp(num("pvpFleeHpPct", pvpCfg_.fleeHpPct), 0, 100);
		pvpCfg_.wallChancePct    = std::clamp(num("pvpWallChancePct", pvpCfg_.wallChancePct), 0, 100);
		pvpCfg_.wallCooldownMs   = num("pvpWallCooldownMs", pvpCfg_.wallCooldownMs);
		pvpCfg_.aoeBiasPct       = std::clamp(num("pvpAoeBiasPct", pvpCfg_.aoeBiasPct), 0, 300);
	} else {
		pvpCfg_ = PvpCfg {};  // no _meta.config at all — use PvP defaults
	}

	size_t totalTemplates = 0;
	for (auto it = doc.begin(); it != doc.end(); ++it) {
		std::string key = it.key();
		if (key.empty() || key[0] == '_') continue;
		// Non-bucket sections handled separately below.
		if (key == "replies" || key == "lexicon" || key == "trade_items") continue;
		// v1 corpus compatibility: world_chat is banter's old name.
		if (key == "world_chat") key = "banter";
		const auto& bucketJson = it.value();
		if (!bucketJson.is_object()) continue;
		ChatBucket bucket;
		if (bucketJson.contains("chance") && bucketJson["chance"].is_number()) {
			int c = bucketJson["chance"].get<int>();
			bucket.chance = static_cast<uint8_t>(std::clamp(c, 0, 100));
		}
		if (bucketJson.contains("templates") && bucketJson["templates"].is_array()) {
			for (const auto& t : bucketJson["templates"]) {
				if (t.is_string()) bucket.templates.push_back(t.get<std::string>());
			}
		}
		// v2 advertising: intent-split arrays (sell/buy/neutral) flattened into
		// templates + parallel intents so the lane filter can subset cheaply.
		static const std::array<std::pair<const char*, uint8_t>, 3> kIntentKeys = {{
			{ "neutral", 0 }, { "sell", 1 }, { "buy", 2 },
		}};
		for (const auto& [intentKey, intentVal] : kIntentKeys) {
			if (!bucketJson.contains(intentKey) || !bucketJson[intentKey].is_array()) continue;
			for (const auto& t : bucketJson[intentKey]) {
				if (!t.is_string()) continue;
				if (bucket.intents.size() < bucket.templates.size()) {
					bucket.intents.resize(bucket.templates.size(), 0);  // plain templates = neutral
				}
				bucket.templates.push_back(t.get<std::string>());
				bucket.intents.push_back(intentVal);
			}
		}
		totalTemplates += bucket.templates.size();
		// Merge instead of emplace: a transitional corpus carrying BOTH
		// world_chat and banter keys must not silently drop whichever bucket
		// the JSON iterator visits second (emplace would no-op).
		auto [dstIt, inserted] = chatCatalog_.try_emplace(key);
		ChatBucket& dst = dstIt->second;
		if (inserted) {
			dst = std::move(bucket);
		} else {
			if (!dst.intents.empty() || !bucket.intents.empty()) {
				dst.intents.resize(dst.templates.size(), 0);
				bucket.intents.resize(bucket.templates.size(), 0);
				dst.intents.insert(dst.intents.end(), bucket.intents.begin(), bucket.intents.end());
			}
			dst.templates.insert(dst.templates.end(),
				std::make_move_iterator(bucket.templates.begin()),
				std::make_move_iterator(bucket.templates.end()));
			dst.chance = std::max(dst.chance, bucket.chance);
			botlog::debug("[BotEngine] Chat bucket '{}' merged from two corpus keys ({} templates total)",
				key, dst.templates.size());
		}
	}

	// ---- Phase F reply catalog ----
	replyCatalog_.clear();
	if (doc.contains("replies") && doc["replies"].is_object()) {
		for (auto it = doc["replies"].begin(); it != doc["replies"].end(); ++it) {
			if (!it.value().is_array()) continue;
			auto& lines = replyCatalog_[it.key()];
			for (const auto& t : it.value()) {
				if (t.is_string()) lines.push_back(t.get<std::string>());
			}
		}
	}

	// ---- lexicon for %creature/%spawn level gating ----
	lexCreatures_.clear();
	lexSpawns_.clear();
	if (doc.contains("lexicon") && doc["lexicon"].is_object()) {
		const auto& lex = doc["lexicon"];
		if (lex.contains("creatures") && lex["creatures"].is_array()) {
			for (const auto& c : lex["creatures"]) {
				if (!c.is_object() || !c.contains("name")) continue;
				lexCreatures_.push_back({
					c["name"].get<std::string>(),
					c.value("level_min", 0), c.value("level_max", 0) });
			}
		}
		if (lex.contains("spawns") && lex["spawns"].is_array()) {
			for (const auto& s : lex["spawns"]) {
				if (!s.is_object() || !s.contains("name")) continue;
				lexSpawns_.push_back({
					s["name"].get<std::string>(), s.value("town", std::string()),
					s.value("level_min", 0), s.value("level_max", 0) });
			}
		}
	}

	// ---- trade catalog: JSON first, legacy hardcoded table as fallback ----
	if (doc.contains("trade_items") && doc["trade_items"].is_array()) {
		for (const auto& itj : doc["trade_items"]) {
			if (!itj.is_object() || !itj.contains("name")) continue;
			TradeEntry e;
			e.name = itj["name"].get<std::string>();
			e.priceMinGp = itj.value("price_min", 0);
			e.priceMaxGp = itj.value("price_max", e.priceMinGp);
			const std::string intent = itj.value("intent", std::string("both"));
			e.intent = (intent == "sell") ? 1 : (intent == "buy") ? 2 : 0;
			if (itj.contains("aliases") && itj["aliases"].is_array()) {
				for (const auto& a : itj["aliases"]) {
					if (a.is_string()) e.aliases.push_back(a.get<std::string>());
				}
			}
			if (!e.name.empty() && e.priceMinGp > 0) tradeCatalog_.push_back(std::move(e));
		}
	}
	if (tradeCatalog_.empty()) {
		// Legacy v1 fallback (subset) — keeps %item/%price functional if a stale
		// phrases.json without trade_items is deployed.
		tradeCatalog_ = {
			{ "sd", 200, 280, 0, {} },
			{ "soft boots", 35000, 42000, 0, {} },
			{ "stone skin amulet", 240000, 290000, 0, { "ssa" } },
			{ "great mana potion", 175, 200, 0, {} },
			{ "royal helmet", 300000, 380000, 0, {} },
			{ "magic plate armor", 850000, 1000000, 0, { "mpa" } },
		};
	}

	// #416: the human chat corpus (data/bot/authored/chat_lines.csv), same reload cycle.
	loadChatCorpus();

	botlog::info("[BotEngine] Loaded chat catalog v2: {} categories, {} templates; trade {} items; "
		"lexicon {} creatures / {} spawns; replies {} groups; mode={} banterShare={}%",
		chatCatalog_.size(), totalTemplates, tradeCatalog_.size(),
		lexCreatures_.size(), lexSpawns_.size(), replyCatalog_.size(),
		chatCfg_.worldChatMode == 0 ? "off" : chatCfg_.worldChatMode == 2 ? "channel" : "local",
		chatCfg_.banterSharePct);
}

// Fix #11: hibernated-bot channel chat. Hibernated bots are off-world (removed via
// removeCreature(isLogout=false), held in hibernationPool_) but still subscribed to
// channels (removeUserFromAllChannels is NOT called by removeCreature for non-logout).
// They can still emit channel posts through their pooled Player ref. Skipped for
// Local Chat since they're not in the world to broadcast to.
void BotEngine::tickHibernatedChat(BotState& bot) {
	const auto& cfg = livenessCfg_;
	if (!cfg.hibernatedChatEnabled) return;
	// No real players online → no reader for channel posts. Skip entirely so
	// hibernated bots do ZERO chat work during night idle. (Cast viewers can't
	// watch hibernated bots — bots with viewers don't hibernate per the cast
	// guard in hibernateBot — so this is safe to gate on real-player count.)
	if (cfg.realPlayerCount == 0) return;
	const int64_t now = OTSYS_TIME();
	// Fast common case. In local/off mode the world-chat timer is intentionally
	// never advanced (see below) and must not defeat this early-exit.
	const bool worldChannelOn = chatCfg_.worldChatMode == 2;
	if ((!worldChannelOn || now < bot.nextWorldChatTime) && now < bot.nextAdvertisingTime) return;

	// Pool ref keeps Player alive across hibernation.
	auto poolIt = hibernationPool_.find(bot.guid);
	if (poolIt == hibernationPool_.end() || !poolIt->second) return;
	const auto& player = poolIt->second;

	// v2 Phase D: hibernated bots only post World Chat in legacy "channel" mode.
	// In "local" mode the banter corpus is a local-say behavior, and hibernated
	// bots are off-world with nobody around to hear them — they keep Advertising
	// (a server-wide trade channel staying active is realistic) and nothing else.
	if (chatCfg_.worldChatMode == 2 && now >= bot.nextWorldChatTime) {
		tryEmitChat(bot, player, "banter", /*channelId=*/3);
		const int32_t minMs = cfg.worldChatIntervalMinMs;
		const int32_t maxMs = cfg.worldChatIntervalMaxMs;
		bot.nextWorldChatTime = now + uniform_random(std::max(1, minMs), std::max(minMs, maxMs));
	}
	if (now >= bot.nextAdvertisingTime) {
		tryEmitChat(bot, player, "advertising", /*channelId=*/5);
		const int32_t minMs = cfg.advertisingIntervalMinMs;
		const int32_t maxMs = cfg.advertisingIntervalMaxMs;
		bot.nextAdvertisingTime = now + uniform_random(std::max(1, minMs), std::max(minMs, maxMs));
	}
}

uint32_t BotEngine::hashRenderedChat(const std::string& text) {
	std::string lower = text;
	std::transform(lower.begin(), lower.end(), lower.begin(),
		[](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
	return static_cast<uint32_t>(std::hash<std::string>{}(lower));
}

std::string BotEngine::renderChatTemplate(const BotState& bot, const std::shared_ptr<Player>& player,
                                          const std::string& tmpl, uint8_t botLane) {
	std::string text = tmpl;
	auto substitute = [&](const std::string& token, const std::string& value) {
		size_t p = 0;
		while ((p = text.find(token, p)) != std::string::npos) {
			text.replace(p, token.size(), value);
			p += value.size();
		}
	};
	auto toLower = [](std::string s) {
		std::transform(s.begin(), s.end(), s.begin(),
			[](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
		return s;
	};

	substitute("%city", bot.townName);
	substitute("%town", bot.townName);
	// Vocation names — index by vocationId (0-10 in canary: baseVoc 1-4 + promotions 5-8, monk 9 /
	// exalted monk 10). #197: 9/10 used to print "ms"/"ed".
	{
		static const std::array<std::string, 13> kVocNames = {
			"none", "sorc", "druid", "pala", "knight",
			"ms", "ed", "rp", "ek",
			"monk", "monk", "rp", "ek",
		};
		const std::string& voc = (bot.vocationId < kVocNames.size())
			? kVocNames[bot.vocationId] : kVocNames[4];
		substitute("%vocation", voc);
	}

	uint32_t level = bot.cachedLevel;
	if (level == 0 && player) level = player->getLevel();

	// %level — exact level reads naturally ("finally 47").
	if (text.find("%level") != std::string::npos) {
		if (level == 0) return {};
		substitute("%level", std::to_string(level));
	}

	// %creature / %spawn — prefer the bot's ACTUAL hunt so first-person claims
	// are true; otherwise pick a level-coherent lexicon entry; otherwise fail so
	// the caller rerolls the template. A level-40 bot bragging about Medusa
	// Tower is an instant bot tell — never emit level-incoherent content.
	const bool wantsCreature = text.find("%creature") != std::string::npos;
	const bool wantsSpawn = text.find("%spawn") != std::string::npos;
	if (wantsCreature || wantsSpawn) {
		// Bracket check: unknown bounds (0) pass; otherwise allow ~30% slack
		// below min / above max so brackets don't have to be exact.
		auto levelOk = [&](int32_t lvlMin, int32_t lvlMax) {
			if (level == 0) return true;  // unknown bot level — don't over-filter
			if (lvlMin > 0 && static_cast<int32_t>(level) < lvlMin - lvlMin / 3) return false;
			if (lvlMax > 0 && static_cast<int32_t>(level) > lvlMax + lvlMax / 3) return false;
			return true;
		};
		const HuntScript* script = nullptr;
		if (bot.huntScriptId != 0) {
			for (const auto& s : huntScripts_) {
				if (s.id == bot.huntScriptId) { script = &s; break; }
			}
		}
		if (wantsSpawn) {
			std::string spawnName;
			if (script) {
				spawnName = script->name;
			} else {
				std::vector<size_t> matches;
				for (size_t i = 0; i < lexSpawns_.size(); ++i) {
					if (levelOk(lexSpawns_[i].levelMin, lexSpawns_[i].levelMax)) matches.push_back(i);
				}
				if (matches.empty()) return {};
				spawnName = lexSpawns_[matches[uniform_random(0, static_cast<int32_t>(matches.size()) - 1)]].name;
			}
			if (spawnName.empty()) return {};  // blank hunt-script name — reroll, never emit a hole
			substitute("%spawn", toLower(spawnName));
		}
		if (wantsCreature) {
			std::string creatureName;
			if (script && !script->targetNames.empty()) {
				creatureName = script->targetNames[uniform_random(
					0, static_cast<int32_t>(script->targetNames.size()) - 1)];
				// bot_hunt_targets rows can hold comma-separated lists — pick one part.
				if (creatureName.find(',') != std::string::npos) {
					std::vector<std::string> parts;
					size_t start = 0;
					while (start <= creatureName.size()) {
						size_t comma = creatureName.find(',', start);
						std::string part = creatureName.substr(start,
							comma == std::string::npos ? std::string::npos : comma - start);
						while (!part.empty() && part.front() == ' ') part.erase(part.begin());
						while (!part.empty() && part.back() == ' ') part.pop_back();
						if (!part.empty()) parts.push_back(std::move(part));
						if (comma == std::string::npos) break;
						start = comma + 1;
					}
					if (!parts.empty()) {
						creatureName = parts[uniform_random(0, static_cast<int32_t>(parts.size()) - 1)];
					}
				}
			} else {
				std::vector<size_t> matches;
				for (size_t i = 0; i < lexCreatures_.size(); ++i) {
					if (levelOk(lexCreatures_[i].levelMin, lexCreatures_[i].levelMax)) matches.push_back(i);
				}
				if (matches.empty()) return {};
				creatureName = lexCreatures_[matches[uniform_random(0, static_cast<int32_t>(matches.size()) - 1)]].name;
			}
			if (creatureName.empty()) return {};
			substitute("%creature", toLower(creatureName));
		}
	}

	// Trade %item/%price/%stack. Entry choice respects the bot's buy/sell lane
	// (intent 0 = both); community alias used ~40% of the time ("wts ssa 290k").
	if (!tradeCatalog_.empty()
	    && (text.find("%item") != std::string::npos || text.find("%price") != std::string::npos
	        || text.find("%stack") != std::string::npos)) {
		const TradeEntry* entry = nullptr;
		for (int i = 0; i < 8 && !entry; ++i) {
			const TradeEntry& cand = tradeCatalog_[uniform_random(
				0, static_cast<int32_t>(tradeCatalog_.size()) - 1)];
			if (cand.intent == 0 || cand.intent == botLane) entry = &cand;
		}
		if (!entry) {
			entry = &tradeCatalog_[uniform_random(0, static_cast<int32_t>(tradeCatalog_.size()) - 1)];
		}
		std::string itemName = entry->name;
		if (!entry->aliases.empty() && uniform_random(1, 100) <= 40) {
			itemName = entry->aliases[uniform_random(0, static_cast<int32_t>(entry->aliases.size()) - 1)];
		}
		substitute("%item", itemName);
		const int32_t price = uniform_random(entry->priceMinGp, std::max(entry->priceMinGp, entry->priceMaxGp));
		// Format price as "1.2kk" for millions, "12k" for thousands, else raw.
		std::string priceStr;
		if (price >= 1000000) {
			priceStr = (price % 1000000 >= 100000)
				? fmt::format("{}.{}kk", price / 1000000, (price % 1000000) / 100000)
				: fmt::format("{}kk", price / 1000000);
		} else if (price >= 1000) {
			priceStr = fmt::format("{}k", price / 1000);
		} else {
			priceStr = std::to_string(price);
		}
		substitute("%price", priceStr);
		substitute("%stack", std::to_string(uniform_random(1, 50)));
	}

	// Strip any leading slash to defang command injection attempts in templates.
	while (!text.empty() && text.front() == '/') text.erase(text.begin());
	return text;
}

bool BotEngine::tryEmitChat(BotState& bot, const std::shared_ptr<Player>& player,
                             const std::string& category, uint16_t channelId) {
	if (!player) return false;
	auto it = chatCatalog_.find(category);
	if (it == chatCatalog_.end() || it->second.templates.empty()) return false;
	const ChatBucket& bucket = it->second;
	if (bucket.chance == 0) return false;
	const auto& cfg = livenessCfg_;
	// Channel chat (channelId > 0) requires at least one real player online to
	// have a reader. Cast viewers see local-say chat from the bot they're
	// watching but don't typically have channels open. Silencing channels when
	// realPlayerCount == 0 eliminates wasted work during night idle.
	if (channelId > 0 && cfg.realPlayerCount == 0) return false;
	// Fix #10: master "try to talk" gate. Scales overall chat rate without
	// touching per-category percentages. 100 = no-op (per-category chances
	// stand alone). 50 = halve overall chat rate. Etc.
	if (cfg.chatMasterChancePct < 100
	    && uniform_random(1, 100) > cfg.chatMasterChancePct) return false;
	if (uniform_random(1, 100) > bucket.chance) return false;

	// Cooldown check (local chat only; channel posts use their own timers).
	const int64_t now = OTSYS_TIME();
	if (channelId == 0) {
		// Fix #1: cached config (was 3 g_configManager calls inside the hot path —
		// missed by the prior cache hotfix 30a503cc5, contributing to mutex churn).
		// Chat cooldown scaled by personality chattyness (4-bit, 0-15).
		// chattyness=0 -> max cooldown, chattyness=15 -> min cooldown.
		const int32_t cdMin = cfg.chatCooldownMinMs;
		const int32_t cdMax = cfg.chatCooldownMaxMs;
		if (now - bot.lastChatTimeMs < cdMin) return false;
		const int32_t cdEffective = cdMax - ((cdMax - cdMin) * static_cast<int32_t>(bot.chattyness()) / 15);
		if (now - bot.lastChatTimeMs < cdEffective && uniform_random(1, 100) > 30) return false;
	}

	// Observer gate for local-say: skip if no real player or cast viewer is on
	// screen. Channel posts (channelId > 0) bypass — they're server-wide.
	// v2: the scan also CAPTURES the first real player's creature id for the
	// per-player flood throttle (the v1 scan broke on first match without
	// recording who it found).
	// #395: timed from here on (the observer scan, render, dedup); the cheap roll / cooldown gates above
	// return before any clock read. Records only inside processBot.
	BotCostScope costScope(BCB_CHAT);
	uint32_t observerPlayerId = 0;
	if (channelId == 0) {
		// Fix #8: anchor early-exit. If there are zero real-player or cast-watched
		// anchors anywhere on the server, no observer can possibly be in spectator
		// range. Skip the Spectators::find scan entirely (was ~2500 wasted scans/sec
		// with all-bots-no-players scenario).
		if (currentAnchors_.empty()) return false;
		bool observed = false;
		auto spectators = Spectators().find<Player>(player->getPosition(), true);
		for (const auto& s : spectators) {
			auto otherPlayer = s ? s->getPlayer() : nullptr;
			if (!otherPlayer) continue;
			if (otherPlayer->getID() == player->getID()) continue;
			if (!otherPlayer->isBotPlayer()) {
				observed = true;
				observerPlayerId = otherPlayer->getID();
				break;  // real player found — best throttle anchor
			}
			if (otherPlayer->getCastViewerCount() > 0) {
				observed = true;  // cast-watched bot counts as an observer; keep
				                  // scanning in case a real player is also on screen
			}
		}
		if (!observed) return false;

		// Phase D per-player flood throttle, ambient categories only: if ANY bot
		// already spoke near this player within the window, stay quiet — a player
		// walking through a bot-dense depot should get ~1 line per half-minute,
		// not a wall of text. Reactive categories (combat/flee/depot) bypass:
		// they're situational, rarer, and multiple bots reacting is plausible.
		const bool ambient = (category == "idle" || category == "banter");
		if (ambient && observerPlayerId != 0) {
			auto thrIt = playerChatThrottle_.find(observerPlayerId);
			if (thrIt != playerChatThrottle_.end()) {
				const int32_t window = uniform_random(chatCfg_.playerThrottleMinMs,
					std::max(chatCfg_.playerThrottleMinMs, chatCfg_.playerThrottleMaxMs));
				if (now - thrIt->second < window) return false;
			}
			// Prune-on-access keeps the map bounded without a periodic sweep.
			if (playerChatThrottle_.size() > 512) {
				std::erase_if(playerChatThrottle_, [&](const auto& kv) {
					return now - kv.second > 10 * 60 * 1000;
				});
			}
		}
	}

	// Advertising lane: personalitySeed parity fixes each bot's buy/sell
	// preference for the session, so one bot doesn't advertise selling an item
	// and then buying it back five minutes later. Neutral templates always pass.
	const bool laneFiltered = !bucket.intents.empty();
	const uint8_t botLane = (bot.personalitySeed & 1) ? 2 : 1;  // 1=sell, 2=buy

	// v2 pick + render + dedup loop. Up to 4 attempts to find a template that
	// (a) passes the bot's lane, (b) isn't in the bot's per-template anti-repeat
	// ring, (c) renders with level-coherent %creature/%spawn data, and (d) for
	// advertising/banter, hasn't been rendered identically by ANY bot within the
	// global window (Phase C). On full failure: channel posts SKIP (an identical
	// line on a server-wide channel is an obvious tell), local-say accepts the
	// last render (a bot going silent mid-interaction is weirder than a repeat).
	int64_t dedupWindowMs = 0;
	if (category == "advertising") dedupWindowMs = chatCfg_.dedupWindowAdvertisingMs;
	else if (category == "banter") dedupWindowMs = chatCfg_.dedupWindowBanterMs;

	std::string text;
	uint32_t idx = 0;
	bool haveCandidate = false;
	bool globallyFresh = false;
	for (int attempt = 0; attempt < 4; ++attempt) {
		const uint32_t candidate = static_cast<uint32_t>(uniform_random(
			0, static_cast<int32_t>(bucket.templates.size()) - 1));
		if (laneFiltered && candidate < bucket.intents.size()) {
			const uint8_t intent = bucket.intents[candidate];
			if (intent != 0 && intent != botLane) continue;  // other lane — reroll
		}
		// Per-bot template ring (mix category hash with idx so categories don't
		// collide in the ring) — same scheme as v1.
		const uint32_t ringHash = static_cast<uint32_t>(std::hash<std::string>{}(category)) ^ candidate;
		bool inRing = false;
		for (size_t i = 0; i < BotState::kChatAntiRepeatRingSize; ++i) {
			if (bot.recentChatRing[i] == ringHash) { inRing = true; break; }
		}
		if (inRing && attempt < 3) continue;

		std::string rendered = renderChatTemplate(bot, player, bucket.templates[candidate], botLane);
		if (rendered.empty()) continue;  // unsatisfiable placeholder (level gate) — reroll

		idx = candidate;
		text = std::move(rendered);
		haveCandidate = true;
		globallyFresh = true;
		if (dedupWindowMs > 0) {
			auto gIt = recentGlobalChat_.find(hashRenderedChat(text));
			if (gIt != recentGlobalChat_.end() && now - gIt->second < dedupWindowMs) {
				globallyFresh = false;
				continue;  // another bot said exactly this recently — reroll
			}
		}
		break;
	}
	if (!haveCandidate || text.empty()) return false;
	if (!globallyFresh && channelId > 0) return false;  // skip beats dup on channels

	// Emit. Fix #3: capture talkToChannel return so we only log real broadcasts,
	// not phantom-successes from bots that aren't channel members.
	bool emitted = false;
	if (channelId == 0) {
		botSayLocal(player, text);
		emitted = true;  // internalCreatureSay has no return; assume success
	} else {
		emitted = g_chat().talkToChannel(player, TALKTYPE_CHANNEL_Y, text, channelId);
	}
	if (!emitted) return false;

	// Update bot ring + timers + global dedup + per-player throttle
	uint32_t hash = static_cast<uint32_t>(std::hash<std::string>{}(category)) ^ idx;
	bot.recentChatRing[bot.recentChatRingNext] = hash;
	bot.recentChatRingNext = static_cast<uint8_t>((bot.recentChatRingNext + 1) % BotState::kChatAntiRepeatRingSize);
	if (channelId == 0) {
		bot.lastChatTimeMs = now;
		if (observerPlayerId != 0) playerChatThrottle_[observerPlayerId] = now;
	}
	const uint32_t textHash = hashRenderedChat(text);
	if (dedupWindowMs > 0) {
		recentGlobalChat_[textHash] = now;
		// Prune-on-insert: drop entries past the largest window once the map
		// grows past its soft bound. ~1024 entries × 16 bytes is nothing; the
		// bound just stops unbounded growth across long uptimes.
		if (recentGlobalChat_.size() > 1024) {
			const int64_t maxWindow = std::max(chatCfg_.dedupWindowAdvertisingMs,
				chatCfg_.dedupWindowBanterMs);
			std::erase_if(recentGlobalChat_, [&](const auto& kv) {
				return now - kv.second > maxWindow;
			});
		}
	}

	// Async telemetry insert (best-effort, opt-in). Only fires on confirmed broadcast
	// AND when botTelemetryEnabled. text_hash = hash of the rendered lowercased line —
	// lets SQL measure the live cross-bot dup rate (Phase E acceptance: <2% in any
	// 15-min window). Never read by runtime logic; dedup is in-memory (recentGlobalChat_).
	if (cfg.telemetryEnabled) {
		g_botDatabaseTasks().execute(fmt::format(
			"INSERT INTO `bot_chat_emissions` (`ts`, `bot_guid`, `category`, `phrase_idx`, `channel_id`, `text_hash`) "
			"VALUES (UNIX_TIMESTAMP(), {}, {}, {}, {}, {})",
			bot.guid, Database::getInstance().escapeString(category), idx, channelId, textHash));
	}

	// Fix #1 (cont.): cached BOT_CHAT_VERBOSE_LOG (was the 3rd missed cache read).
	if (cfg.chatVerboseLog) {
		botlog::debug("[BOT:CHAT] guid={} cat={} ch={} text='{}'",
			bot.guid, category, channelId, text);
	}
	return true;
}

// ============================================================================
// BOT_CHAT_LIVENESS_V2 Phase F: keyword replies (local say + PMs)
// ============================================================================

// Crude keyword classifier. Word-boundary matching on the lowercased text.
// Priority: concrete intents (price/trade) beat social fillers (greeting), so
// "hi, how much for the ssa?" lands in price_query. Local-say returns "" when
// nothing matches (bots must NOT butt into every nearby conversation); PMs
// fall back to "generic" — a PM is always addressed at the bot.
std::string BotEngine::classifyReplyTrigger(const std::string& text, bool isPm) {
	std::string lower = " ";
	lower.reserve(text.size() + 2);
	for (char ch : text) {
		lower += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	}
	lower += ' ';
	// Strip punctuation into spaces so "hi!" / "price?" still word-match.
	for (char& ch : lower) {
		if (ch == '!' || ch == '?' || ch == '.' || ch == ',' || ch == ':' || ch == ';') ch = ' ';
	}
	auto hasWord = [&](const char* word) {
		const std::string needle = std::string(" ") + word + " ";
		return lower.find(needle) != std::string::npos;
	};
	if (lower.find(" how much ") != std::string::npos || hasWord("price") || hasWord("pc")) {
		return "price_query";
	}
	if (hasWord("wts") || hasWord("wtb") || hasWord("trade") || hasWord("selling") || hasWord("buying")) {
		return "trade_query";
	}
	if (hasWord("ty") || hasWord("thx") || hasWord("thanks") || lower.find(" thank you ") != std::string::npos) {
		return "thanks";
	}
	if (hasWord("bye") || hasWord("cya") || hasWord("gl")) {
		return "bye";
	}
	if (hasWord("hi") || hasWord("hello") || hasWord("hey") || hasWord("yo")
	    || hasWord("sup") || hasWord("hiho")) {
		return "greeting";
	}
	return isPm ? "generic" : "";
}

// #122: who may answer a keyword said out loud. Baseline B7 (runs/bl_b7, bl_b7b): 0 of 15 local
// keywords answered at the Thais depot, because only IDLE/DWELLING bots were eligible and the bots
// actually standing near a player there are mostly TRAVELING -- walking to or from the boat.
// A real player walking past answers "hi" without stopping, so a traveller that is WALKING
// (walk_to_boat / walk_from_boat / arrived) and not mid floor-change may answer too. Never: a bot
// at the boat NPC or in the ride itself (at_boat / teleported -- it is about to vanish), a
// hibernated bot (it has no body to say anything with), a paused one, or any other state
// (combat, hunting, party, PvP).
namespace {
	enum class ReplyEligibility { Stationary, Walking, No };

	ReplyEligibility localReplyEligibility(const BotState& bot) {
		if (!bot.active || bot.hibernated || bot.aiPaused || bot.resident) return ReplyEligibility::No;
		if (bot.state == BotAIState::IDLE || bot.state == BotAIState::DWELLING) return ReplyEligibility::Stationary;
		if (bot.state == BotAIState::TRAVELING && bot.fcState == FloorChangeState::NONE
		    && (bot.travelPhase == "walk_to_boat" || bot.travelPhase == "walk_from_boat" || bot.travelPhase == "arrived")) {
			return ReplyEligibility::Walking;
		}
		return ReplyEligibility::No;
	}

	// [CHAT_REPLY] lines are rate-limited per kind (1/s each): a player spamming keywords must not
	// turn them into a journal flood. said/dropped follow a queued line, so they are bounded too.
	int64_t s_lastNoResponderLogMs = 0;
	int64_t s_lastSkippedLogMs = 0;
	int64_t s_lastQueuedLogMs = 0;

	// #122 (review): ONE earshot predicate, used both to pick a responder and at fire time. A say is
	// seen on the speaker's screen: |dx| <= 8, |dy| <= 6, same floor.
	bool inSayEarshot(const Position& a, const Position& b) {
		return a.z == b.z && std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)) <= 8
			&& std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)) <= 6;
	}

	// #122 follow-up (P5): how long a responder's BODY stays in earshot of the speaker, replaying
	// its pending walk queue (Creature::listWalkDir, consumed from the back) at its real step
	// duration. Runs p5c_f122/p5p_f122b (cli-p1.ndjson): bots cross this 17x13 box in ~2 s median
	// at ~100-150 ms/step, and the ones heading south to the (32345,32225) exit leave it in ~1 s --
	// so a 1.5-2.5 s typing delay was a coin flip in BOTH builds. Also covers IDLE/DWELLING bots
	// that are walking (a POI walk): p5p_f122b Dalgorsh was st=IDLE and moving 7 tiles/s.
	// Returns horizonMs when the body is still in earshot at the horizon (or is not walking). The
	// queue is one chunk: when it runs out we assume the bot stops; fire time re-checks anyway.
	// walkDirs = the body's listWalkDir (protected in Creature; the BotEngine caller is a friend).
	int32_t earshotRemainingMs(Player& body, const std::vector<Direction>& walkDirs, const Position& speaker, int32_t horizonMs) {
		Position p = body.getPosition();
		if (!inSayEarshot(p, speaker)) return 0;
		int32_t t = 0;
		for (auto it = walkDirs.rbegin(); it != walkDirs.rend() && t < horizonMs; ++it) {
			t += std::max<int32_t>(50, body.getStepDuration(*it));
			p = getNextPosition(*it, p);
			if (!inSayEarshot(p, speaker)) return t;
		}
		return horizonMs;
	}
}

// #105: does `lowerText` (lowercased, punctuation already turned into spaces, padded with a space
// on both ends) address this bot by name? The full name, or its first word when that word is at
// least 3 letters ("santiago, how much?"). Word-bounded so "al" never matches "all".
namespace {
	std::string chatLowerPadded(const std::string& text) {
		std::string lower = " ";
		lower.reserve(text.size() + 2);
		for (char ch : text) {
			char c = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			if (c == '!' || c == '?' || c == '.' || c == ',' || c == ':' || c == ';') c = ' ';
			lower += c;
		}
		lower += ' ';
		return lower;
	}

	bool chatAddressesName(const std::string& lowerPadded, const std::string& botName) {
		std::string name;
		name.reserve(botName.size());
		for (char ch : botName) name += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		if (name.empty()) return false;
		if (lowerPadded.find(" " + name + " ") != std::string::npos) return true;
		const size_t sp = name.find(' ');
		if (sp == std::string::npos || sp < 3) return false;
		return lowerPadded.find(" " + name.substr(0, sp) + " ") != std::string::npos;
	}

	int32_t chatWordCount(const std::string& lowerPadded) {
		int32_t n = 0;
		bool in = false;
		for (char c : lowerPadded) {
			if (c == ' ') { in = false; continue; }
			if (!in) { ++n; in = true; }
		}
		return n;
	}

	// Intent strength of the keyword group alone. Concrete questions are always worth an answer;
	// a social filler is, only when it is the whole line ("hi", "ty m8") -- buried in a long
	// sentence it is the player talking to someone else.
	int32_t chatKeywordScore(const std::string& group, int32_t words) {
		if (group.empty() || group == "generic") return 0;
		if (group == "price_query" || group == "trade_query") return 3;
		return words <= 4 ? 3 : 2;
	}

	int64_t s_lastConvoLogMs = 0;
}

namespace {
	// #416: a real player's free text -> a corpus class, for picking a corpus reply class.
	uint8_t corpusClassOfText(const std::string& text) {
		std::string low;
		for (char ch : text) low += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		if (!low.empty() && low.back() == '?') return 2;
		if (low.find("lol") != std::string::npos || low.find("haha") != std::string::npos || low.find("xd") != std::string::npos
		    || low.find("hehe") != std::string::npos || low.find("rofl") != std::string::npos) {
			return 1;
		}
		return 0;
	}
}

void BotEngine::onPlayerSayNearBots(uint32_t playerId, const Position& pos, const std::string& text) {
	// #71: the partner of an open bot trade is negotiating ("2 ghp", "all", "yes"): not small talk.
	// #450: a local "wtb X" is no longer routed (the router hears the Advertising channel only).
	if (tradeHearPartner(playerId, text, 0)) return;
	// #416 human chat corpus: a line no keyword reply is for may still get a corpus answer from a
	// bot nearby (botChatReplyPlayerPct; botChatCorpus on only).
	if (classifyReplyTrigger(text, /*isPm=*/false).empty()) {
		corpusOfferReply(nullptr, playerId, pos, -1, corpusClassOfText(text), 1);
	}
	// #23: an insult said near bots may draw a rude ASCII figure from the nearest bot that could
	// answer out loud (standing first). Rolled before the keyword pipeline, which ignores insults.
	if (chatCfg_.asciiEnabled && chatCfg_.asciiInsultPct > 0 && asciiInsultText(text)
	    && uniform_random(1, 100) <= chatCfg_.asciiInsultPct) {
		BotState* pick = nullptr;
		int32_t bestRank = INT32_MAX;
		for (auto& b : bots_) {
			if (!b.active || b.hibernated || !inSayEarshot(b.currentPos, pos)) continue;
			const ReplyEligibility e = localReplyEligibility(b);
			if (e == ReplyEligibility::No) continue;
			const int32_t rank = (e == ReplyEligibility::Walking ? 100 : 0)
				+ std::max(std::abs(static_cast<int32_t>(b.currentPos.x) - static_cast<int32_t>(pos.x)),
				           std::abs(static_cast<int32_t>(b.currentPos.y) - static_cast<int32_t>(pos.y)));
			if (rank < bestRank) {
				bestRank = rank;
				pick = &b;
			}
		}
		if (pick) asciiQueue(*pick, playerId, 3, "insult", OTSYS_TIME());
	}
	if (replyCatalog_.empty() || chatCfg_.replyChancePct <= 0) return;
	const int64_t now = OTSYS_TIME();

	// One queued reply per player at a time -- stops "hi hi hi" from queueing a
	// chorus before the first reply even fires.
	for (const auto& pending : pendingReplies_) {
		if (pending.playerId == playerId) return;
	}

	// #105: the conversation this line belongs to. A thread lives while the player keeps talking
	// (each line re-arms the window), so it is judged against the PREVIOUS line's time.
	if (conversations_.size() > 256) {
		std::erase_if(conversations_, [&](const auto& kv) {
			return now - kv.second.lastSayMs > std::max<int64_t>(chatCfg_.convoOwnerWindowMs, 60000);
		});
	}
	Conversation& convo = conversations_[playerId];
	const bool threadLive = convo.ownerGuid != 0 && now - convo.lastSayMs < chatCfg_.convoOwnerWindowMs;
	if (!threadLive) {
		convo = Conversation {};
	}
	convo.lastSayMs = now;

	const std::string lower = chatLowerPadded(text);
	const int32_t words = chatWordCount(lower);
	std::string group = classifyReplyTrigger(text, /*isPm=*/false);

	// Pick the NEAREST eligible bot within earshot (most natural responder). A bot that is standing
	// still (IDLE/DWELLING) is preferred over a walking traveller at any distance: it will still
	// be there when the reply fires. A traveller is the fallback, not a giving-up point.
	// P5 follow-up: "walking" is decided by the BODY (a non-empty walk queue), not by the AI state --
	// an IDLE/DWELLING bot on a POI walk crosses the player's screen just as fast as a traveller. A
	// candidate whose body leaves earshot before the shortest acceptable reply is skipped ("leaving").
	const int32_t delayMax = std::max(chatCfg_.replyDelayMinMs, chatCfg_.replyDelayMaxMs);
	const int32_t delayFloor = std::min(chatCfg_.replyDelayMinMs, 800);
	constexpr int32_t kEarshotMarginMs = 200;
	struct Cand {
		BotState* bot = nullptr;
		int32_t rank = INT32_MAX;
		bool walking = false;
		int32_t stayMs = 0;
		Position bodyPos;
	};
	Cand best;       // nearest eligible bot (opens a thread)
	Cand addressed;  // a bot the line names
	Cand owner;      // the thread's owner, when it can answer
	const char* ownerWhy = "absent";
	uint32_t inRange = 0, ineligible = 0, cooling = 0, leaving = 0;
	std::array<uint32_t, 10> inelByState {};
	for (auto& bot : bots_) {
		if (!bot.active || !inSayEarshot(bot.currentPos, pos)) continue;
		inRange++;
		const bool isOwner = threadLive && bot.guid == convo.ownerGuid;
		const bool named = chatAddressesName(lower, bot.name);
		const ReplyEligibility e = localReplyEligibility(bot);
		if (e == ReplyEligibility::No) {
			ineligible++;
			const auto si = static_cast<size_t>(bot.state);
			if (si < inelByState.size()) inelByState[si]++;
			if (isOwner) ownerWhy = "ineligible";
			continue;
		}
		// The owner of a live thread (and a bot addressed by name) answers on the short
		// conversation floor; everyone else on the long ambient per-bot cooldown.
		const int32_t cd = (isOwner || named) ? chatCfg_.convoReplyCooldownMs : chatCfg_.replyCooldownPerBotMs;
		if (now - bot.lastReplyTimeMs < cd) {
			cooling++;
			if (isOwner) ownerWhy = "cooling";
			continue;
		}
		const auto body = g_game().getPlayerByGUID(bot.guid);
		if (!body || body->isRemoved()) { ineligible++; continue; }
		const Position bodyPos = body->getPosition();
		const int32_t stayMs = earshotRemainingMs(*body, body->listWalkDir, pos, delayMax);
		if (stayMs < delayFloor + kEarshotMarginMs) {
			leaving++;
			if (isOwner) ownerWhy = "leaving";
			continue;
		}
		const bool walking = e == ReplyEligibility::Walking || !body->listWalkDir.empty();
		const int32_t dist = std::max(
			std::abs(static_cast<int32_t>(bodyPos.x) - static_cast<int32_t>(pos.x)),
			std::abs(static_cast<int32_t>(bodyPos.y) - static_cast<int32_t>(pos.y)));
		// Standing first; among walkers, the one that stays on screen longest, then the nearest.
		const int32_t rank = walking ? 1000 + (delayMax - stayMs) / 100 * 10 + dist : dist;
		const Cand c { &bot, rank, walking, stayMs, bodyPos };
		if (isOwner) owner = c;
		if (named && rank < addressed.rank) addressed = c;
		if (rank < best.rank) best = c;
	}

	// Who may answer. Addressed by name beats everything (and takes the thread over); inside a
	// live thread ONLY the owner may answer; otherwise the nearest eligible bot opens a thread.
	Cand chosen;
	const char* ownReason = "first";
	bool inThread = false;
	if (addressed.bot) {
		chosen = addressed;
		inThread = threadLive && addressed.bot->guid == convo.ownerGuid;
		ownReason = threadLive ? "transfer" : "addressed";
		if (group.empty()) group = "generic";
	} else if (threadLive && !owner.bot && std::string_view(ownerWhy) == "cooling") {
		// The owner is right here and just answered: the thread is still its own. Nobody else
		// jumps in; the player's next line (past the short floor) goes to the owner again.
		if (now - s_lastConvoLogMs >= 1000) {
			s_lastConvoLogMs = now;
			botlog::debug("[CHAT_CONVO] held owner_guid={} player={} reason=owner-cooling others_in_range={}",
				convo.ownerGuid, playerId, inRange);
		}
		return;
	} else if (threadLive && owner.bot) {
		chosen = owner;
		inThread = true;
	} else {
		// No thread, or its owner walked off / went busy (absent, leaving, ineligible): a thread
		// whose owner is gone must not silence everyone else for as long as the player talks.
		if (threadLive) {
			botlog::debug("[CHAT_CONVO] release owner_guid={} player={} reason=owner-{}", convo.ownerGuid, playerId, ownerWhy);
			const int64_t keepSay = convo.lastSayMs;
			convo = Conversation {};
			convo.lastSayMs = keepSay;
		}
		chosen = best;
	}
	if (inThread && convo.ended) {
		if (now - s_lastConvoLogMs >= 1000) {
			s_lastConvoLogMs = now;
			botlog::debug("[CHAT_CONVO] silent bot='{}' player={} reason=ended exchanges={}",
				chosen.bot->name, playerId, convo.exchanges);
		}
		return;
	}

	if (!chosen.bot) {
		if (group.empty()) return;
		if (now - s_lastNoResponderLogMs >= 1000) {
			s_lastNoResponderLogMs = now;
			std::string inel;
			for (size_t i = 0; i < inelByState.size(); ++i) {
				if (inelByState[i]) {
					inel += fmt::format("{}{}:{}", inel.empty() ? "" : ",", botStateName(static_cast<BotAIState>(i)), inelByState[i]);
				}
			}
			botlog::debug("[CHAT_REPLY] none group={} at=({},{},{}) bots_in_range={} ineligible={} cooling={} leaving={} inel=[{}]",
				group, pos.x, pos.y, pos.z, inRange, ineligible, cooling, leaving, inel);
		}
		return;
	}

	// Intent gate. A line nobody could take as meant for a bot is not answered at all.
	const int32_t score = chatKeywordScore(group, words) + (addressed.bot ? 3 : 0) + (inThread ? 1 : 0);
	if (group.empty() || score < chatCfg_.replyIntentGate) {
		if ((inThread || addressed.bot) && now - s_lastSkippedLogMs >= 1000) {
			s_lastSkippedLogMs = now;
			botlog::debug("[CHAT_REPLY] skipped bot='{}' group={} reason=intent(score={} gate={})",
				chosen.bot->name, group.empty() ? "-" : group, score, chatCfg_.replyIntentGate);
		}
		return;
	}
	const int32_t chance = (inThread || addressed.bot) ? chatCfg_.convoReplyChancePct : chatCfg_.replyChancePct;
	if (uniform_random(1, 100) > chance) {
		if (now - s_lastSkippedLogMs >= 1000) {
			s_lastSkippedLogMs = now;
			botlog::debug("[CHAT_REPLY] skipped bot='{}' group={} reason=chance({}%)", chosen.bot->name, group, chance);
		}
		return;  // an opening line that lost the roll opens no thread: the next line gets a fresh pick
	}

	// Thread bookkeeping. A new owner starts a fresh thread; the cap answer is the last one.
	if (!inThread) {
		convo.ownerGuid = chosen.bot->guid;
		convo.exchanges = 0;
		convo.ended = false;
		convo.recentLines.clear();
		botlog::debug("[CHAT_CONVO] own bot='{}' player={} reason={} score={}", chosen.bot->name, playerId, ownReason, score);
	}
	convo.exchanges++;
	if (group == "bye" || convo.exchanges >= chatCfg_.convoExchangeCap) {
		const bool capped = group != "bye";
		convo.ended = true;
		if (capped && replyCatalog_.count("bye") > 0) group = "bye";  // close the thread politely
		botlog::debug("[CHAT_CONVO] end bot='{}' player={} exchanges={} reason={}",
			chosen.bot->name, playerId, convo.exchanges, capped ? "cap" : "bye");
	}

	// A walker answers from the quick end of the typing delay: it keeps walking while it types, and
	// a 5 s pause would carry it out of earshot. Either way the reply must land while the body is
	// still on the speaker's screen (stayMs, from its walk queue), so the delay is capped there.
	int32_t delay = chosen.walking
		? uniform_random(chatCfg_.replyDelayMinMs, std::min(delayMax, chatCfg_.replyDelayMinMs + 1000))
		: uniform_random(chatCfg_.replyDelayMinMs, delayMax);
	if (delay > chosen.stayMs - kEarshotMarginMs) {
		delay = std::max(delayFloor, chosen.stayMs - kEarshotMarginMs);
	}
	chosen.bot->lastReplyTimeMs = now;  // reserve immediately so the next say cannot double-book
	pendingReplies_.push_back({ now + delay, chosen.bot->guid, playerId, /*isPm=*/false, group });
	if (now - s_lastQueuedLogMs >= 1000) {
		s_lastQueuedLogMs = now;
		botlog::debug("[CHAT_REPLY] queued bot='{}' st={} walking={} dist={} group={} delayMs={} stayMs={} bot=({},{},{}) convo={}/{} score={} inRange={}",
			chosen.bot->name, botStateName(chosen.bot->state), chosen.walking ? 1 : 0,
			std::max(std::abs(static_cast<int32_t>(chosen.bodyPos.x) - static_cast<int32_t>(pos.x)),
			         std::abs(static_cast<int32_t>(chosen.bodyPos.y) - static_cast<int32_t>(pos.y))),
			group, delay, chosen.stayMs, chosen.bodyPos.x, chosen.bodyPos.y, chosen.bodyPos.z,
			convo.exchanges, chatCfg_.convoExchangeCap, score, inRange);
	}
}

void BotEngine::onPlayerPmToBot(uint32_t botGuid, uint32_t playerId, const std::string& text) {
	if (isResident(botGuid)) { // No small talk, no deal, no command
		return;
	}
	// #71/#72: a PM from the player this bot is trading with, or holding for after a routed wts/wtb
	// ("where are you", "how much for 50"). Only those two; every other PM falls through.
	if (tradeHearPm(botGuid, playerId, text)) return;
	// #91: a PM that is a command verb ("follow", "@ek stay", "who") is answered by the verb layer
	// (bot_verb.cpp) and never also gets a small-talk reply. Ordinary chat falls through.
	if (const auto speakerCreature = g_game().getCreatureByID(playerId)) {
		if (const auto speaker = speakerCreature->getPlayer();
		    speaker && handleVerb(fmt::format("pm:{}", botGuid), speaker, botGuid, text, nullptr)) {
			return;
		}
	}
	if (replyCatalog_.empty() || chatCfg_.pmReplyChancePct <= 0) return;
	BotState* bot = getBotState(botGuid);
	if (!bot) return;
	const int64_t now = OTSYS_TIME();
	// Hard 10s floor between PM replies per bot -- a PM is direct, so the usual
	// reply cooldown would feel like being ignored, but instant machine-gun
	// replies to spam would be worse.
	if (now - bot->lastReplyTimeMs < 10000) return;
	for (const auto& pending : pendingReplies_) {
		if (pending.botGuid == botGuid && pending.isPm) return;
	}
	// #105: a PM is addressed by definition, so it opens (or continues) a thread owned by this bot,
	// and the same cap applies: past it the bot stops answering until the player goes quiet.
	Conversation& convo = conversations_[playerId];
	const bool threadLive = convo.ownerGuid == botGuid && now - convo.lastSayMs < chatCfg_.convoOwnerWindowMs;
	if (!threadLive) {
		convo = Conversation {};
		convo.ownerGuid = botGuid;
	}
	convo.lastSayMs = now;
	if (convo.ended) {
		botlog::debug("[CHAT_CONVO] silent bot='{}' player={} reason=ended exchanges={} pm=1", bot->name, playerId, convo.exchanges);
		return;
	}
	if (uniform_random(1, 100) > chatCfg_.pmReplyChancePct) return;
	std::string group = classifyReplyTrigger(text, /*isPm=*/true);
	convo.exchanges++;
	if (group == "bye" || convo.exchanges >= chatCfg_.convoExchangeCap) {
		const bool capped = group != "bye";
		convo.ended = true;
		if (replyCatalog_.count("bye") > 0) group = "bye";
		botlog::debug("[CHAT_CONVO] end bot='{}' player={} exchanges={} reason={} pm=1",
			bot->name, playerId, convo.exchanges, capped ? "cap" : "bye");
	}

	bot->lastReplyTimeMs = now;
	pendingReplies_.push_back({
		now + uniform_random(chatCfg_.replyDelayMinMs,
			std::max(chatCfg_.replyDelayMinMs, chatCfg_.replyDelayMaxMs)),
		botGuid, playerId, /*isPm=*/true, group });
}

void BotEngine::processPendingReplies(int64_t now) {
	processPendingAscii(now); // #23 reactive ASCII figures
	if (pendingReplies_.empty()) return;
	for (auto it = pendingReplies_.begin(); it != pendingReplies_.end();) {
		if (now < it->fireAtMs) {
			++it;
			continue;
		}
		const PendingReply reply = *it;
		it = pendingReplies_.erase(it);

		auto catIt = replyCatalog_.find(reply.group);
		if (catIt == replyCatalog_.end() || catIt->second.empty()) continue;
		// #105 anti-repeat: inside a thread the owner does not say one of its last few lines again
		// ("you just said that"). A handful of re-rolls; a tiny catalog may still repeat.
		auto convoIt = conversations_.find(reply.playerId);
		Conversation* convo = (convoIt != conversations_.end() && convoIt->second.ownerGuid == reply.botGuid)
			? &convoIt->second : nullptr;
		uint32_t lineIdx = 0;
		for (int attempt = 0; attempt < 6; ++attempt) {
			lineIdx = static_cast<uint32_t>(uniform_random(0, static_cast<int32_t>(catIt->second.size()) - 1));
			if (!convo) break;
			const size_t h = std::hash<std::string> {}(catIt->second[lineIdx]);
			if (std::find(convo->recentLines.begin(), convo->recentLines.end(), h) == convo->recentLines.end()) break;
		}
		const std::string& line = catIt->second[lineIdx];

		// Re-resolve both parties — either may have moved on in the delay window.
		auto target = g_game().getCreatureByID(reply.playerId);
		auto targetPlayer = target ? target->getPlayer() : nullptr;
		if (!targetPlayer || targetPlayer->isRemoved()) continue;
		auto botPlayer = g_game().getPlayerByGUID(reply.botGuid);
		if (!botPlayer && reply.isPm) {
			botPlayer = getHibernatedBotPlayer(reply.botGuid);  // PMs work from hibernation
		}
		if (!botPlayer) {
			// Was silent: a local responder hibernated (left g_game) mid-delay. p5c_f122 Santiago
			// Darkfrost was queued and never said/dropped.
			if (!reply.isPm) {
				botlog::debug("[CHAT_REPLY] dropped guid={} group={} reason=gone", reply.botGuid, reply.group);
			}
			continue;
		}

		if (reply.isPm) {
			targetPlayer->sendPrivateMessage(botPlayer, TALKTYPE_PRIVATE_FROM, line);
		} else {
			if (botPlayer->isRemoved()) {  // hibernated mid-delay — can't local-say
				botlog::debug("[CHAT_REPLY] dropped guid={} group={} reason=hibernated", reply.botGuid, reply.group);
				continue;
			}
			// #122: a walking responder may have moved on during the typing delay. A say is heard
			// on the speaker's screen (8 x 6 tiles); past that the player would never see it, so
			// do not pretend it was an answer.
			const Position botAt = botPlayer->getPosition();
			const Position playerAt = targetPlayer->getPosition();
			if (!inSayEarshot(botAt, playerAt)) {
				botlog::debug("[CHAT_REPLY] dropped guid={} group={} reason=out-of-earshot bot=({},{},{}) player=({},{},{})",
					reply.botGuid, reply.group, botAt.x, botAt.y, botAt.z, playerAt.x, playerAt.y, playerAt.z);
				continue;
			}
			// #198: a watched bot answering out loud turns to the player it answers.
			if (BotState* faceBot = getBotState(reply.botGuid)) {
				const int32_t facePct = botMoveFaceSpeakerPct(*faceBot);
				if (facePct > 0 && botMoveObserved(*faceBot, botPlayer)) {
					s_move60sFaceSpeakerSeen++;
					if (uniform_random(1, 100) <= facePct) {
						s_move60sFaceSpeaker++;
						botMoveFaceCreature(*faceBot, botPlayer, playerAt, "speaker");
					}
				}
			}
			botSayLocal(botPlayer, line);
		}
		// #122: always-on server truth for replies (they are rare: one per player say at most).
		// bot_chat_emissions has been dark since 2026-06-22 by design -- botTelemetryEnabled
		// defaults false (faaf0d585, public-distribution prep) -- so acceptance reads this line.
		// #105: owner=1 when the speaker owns the player's thread -- the acceptance invariant
		// (a local reply from a non-owner, owner=0, would mean another bot jumped in).
		const bool isOwner = convo != nullptr;
		if (convo && chatCfg_.convoAntiRepeat > 0) {
			convo->recentLines.push_back(std::hash<std::string> {}(line));
			if (convo->recentLines.size() > static_cast<size_t>(chatCfg_.convoAntiRepeat)) {
				convo->recentLines.erase(convo->recentLines.begin());
			}
		}
		botlog::debug("[CHAT_REPLY] said bot='{}' pm={} group={} owner={} convo={}", botPlayer->getName(),
			reply.isPm ? 1 : 0, reply.group, isOwner ? 1 : 0, convo ? convo->exchanges : 0);

		if (BotState* botState = getBotState(reply.botGuid)) {
			botState->lastChatTimeMs = now;  // a reply counts as chat for ambient pacing
			// #23: a bot that just answered a greeting / thanks out loud may follow with a figure.
			if (!reply.isPm && chatCfg_.asciiEnabled) {
				const bool greet = reply.group == "greeting" && uniform_random(1, 100) <= chatCfg_.asciiGreetPct;
				const bool thanks = reply.group == "thanks" && uniform_random(1, 100) <= chatCfg_.asciiThanksPct;
				if (greet || thanks) asciiQueue(*botState, reply.playerId, 2, greet ? "greet" : "thanks", now);
			}
		}
		playerChatThrottle_[reply.playerId] = now;

		if (livenessCfg_.telemetryEnabled) {
			g_botDatabaseTasks().execute(fmt::format(
				"INSERT INTO `bot_chat_emissions` (`ts`, `bot_guid`, `category`, `phrase_idx`, `channel_id`, `text_hash`) "
				"VALUES (UNIX_TIMESTAMP(), {}, {}, {}, {}, {})",
				reply.botGuid, Database::getInstance().escapeString("reply_" + reply.group),
				lineIdx, reply.isPm ? 1 : 0, hashRenderedChat(line)));
		}
		if (livenessCfg_.chatVerboseLog) {
			botlog::debug("[BOT:CHAT:REPLY] guid={} group={} pm={} text='{}'",
				reply.botGuid, reply.group, reply.isPm, line);
		}
	}
}

// ============================================================================
// #416 human chat corpus in local speech (ported from feat/humanlike-behaviour-model round 2,
// BOT_HUMAN_BEHAVIOUR_MODEL.md section 5.1, + its later fixes: slur / hate-speech filter, contact
// filter, situations, unquoted lines)
//
// data/bot/authored/chat_lines.csv: lines real players said in recordings, by class (other laugh
// question greet bye trade art spam), language and situation, with the corpus weight (occurrences)
// and an English rendering; chat_pairs.csv: which line answered which (said by someone else within
// 10 s and 7 tiles); chat_langs.csv: the chatting characters' languages. Generated by
// tools/behaviour_mining/scripts/make_chat_lines_csv.py on the behaviour branch (names are %name,
// no contacts, no slurs or hate speech).
//
// On main nothing schedules chat but the ambient local-chat slot (tickLivenessBehaviors), so with
// botChatCorpus on that slot says a corpus line (corpusAmbientSay) under tryEmitChat's own gates:
// master chance, the idle bucket's chance, the chattiness-scaled cooldown, the observer gate (a
// real player or a cast-watched bot on screen) and the per-player throttle (phrases.json window).
// On top: a burst (the same bot's follow-up line, botChatBurstPct), conversations (a nearby bot
// answers from the mined reply pairs, botChatReplyPct, decaying per exchange), and a corpus answer
// to a real player's line no keyword reply took (botChatReplyPlayerPct). Each bot speaks one stable
// language (drawn from the speaker shares, per guid); botChatLanguages lists the languages that may
// be spoken as such, every other bot says the English rendering. Local say only, never a channel.
// Journal: "[CHAT_CORPUS] loaded ..." per load, "[CHAT_CORPUS] 10min ..." counters, one line per
// spoken corpus line for cast-watched / verbose bots (botChatCorpusLogAll: every bot).
// ============================================================================

namespace {
	constexpr const char* kCorpusClsNames[] = { "other", "laugh", "question", "greet", "bye", "trade", "art", "spam" };
	static_assert(std::size(kCorpusClsNames) == BotEngine::kCorpusClsCount);
	static_assert(std::string_view(kCorpusClsNames[6]) == "art"); // #23 tests cls == 6 for art
	constexpr const char* kSitNames[] = { "idle_town", "depot", "temple", "hunt", "party", "pvp", "trade", "greet", "npc", "react", "reply" };
	static_assert(std::size(kSitNames) == BotEngine::kChatSitCount);

	int32_t corpusClsIndex(const std::string& s) {
		for (size_t i = 0; i < std::size(kCorpusClsNames); i++) {
			if (s == kCorpusClsNames[i]) return static_cast<int32_t>(i);
		}
		return -1;
	}

	// botChatLanguages aliases -> ISO 639-1.
	std::string corpusLangAlias(std::string v) {
		v = botCsvLower(botCsvTrim(v));
		static const std::array<std::pair<const char*, const char*>, 34> kAlias = { {
			{ "eng", "en" }, { "english", "en" }, { "uk", "en" }, { "us", "en" },
			{ "swe", "sv" }, { "se", "sv" }, { "swedish", "sv" },
			{ "port", "pt" }, { "por", "pt" }, { "br", "pt" }, { "pt-br", "pt" }, { "portuguese", "pt" },
			{ "pol", "pl" }, { "polish", "pl" },
			{ "sp", "es" }, { "spa", "es" }, { "esp", "es" }, { "spanish", "es" },
			{ "ger", "de" }, { "deu", "de" }, { "german", "de" },
			{ "dut", "nl" }, { "nld", "nl" }, { "dutch", "nl" },
			{ "nor", "no" }, { "nb", "no" }, { "norwegian", "no" },
			{ "dan", "da" }, { "dk", "da" }, { "danish", "da" },
			{ "fin", "fi" }, { "finnish", "fi" }, { "*", "all" }, { "every", "all" },
		} };
		for (const auto& [a, b] : kAlias) {
			if (v == a) return b;
		}
		return v;
	}

	int32_t corpusCheb(const Position& a, const Position& b) {
		return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
		                std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
	}

	double corpusUnit() {
		return (static_cast<double>(uniform_random(1, 1 << 30)) - 0.5) / static_cast<double>(1 << 30);
	}

	// Lognormal through (p50, p90) ms, clamped.
	int64_t corpusLogNormalMs(int32_t p50, int32_t p90, int64_t lo, int64_t hi) {
		const double sigma = p90 > p50 && p50 > 0 ? std::log(static_cast<double>(p90) / p50) / 1.2815515655446004 : 0.0;
		const double z = std::sqrt(-2.0 * std::log(corpusUnit())) * std::cos(2.0 * 3.141592653589793 * corpusUnit());
		return std::clamp<int64_t>(static_cast<int64_t>(std::max(1, p50) * std::exp(sigma * z)), lo, hi);
	}

	// Owner rule (967aad088): no slurs or hate speech; insults and swearing
	// stay. The behaviour branch filtered the CSV; a few spellings slipped through ("fagget",
	// "niggah", "homo"), so the loader re-checks every line against the banned prefixes below
	// (a hit drops the line).
	bool corpusBannedLine(const std::string& a, const std::string& b) {
		auto bad = [](const std::string& s) {
			std::string w;
			auto word = [&]() {
				if (w.empty()) return false;
				const bool hit = w.starts_with("nigg") || (w.starts_with("jew") && !w.starts_with("jewel"))
					|| w.starts_with("gay") || w.find("fag") != std::string::npos || w == "homo" || w == "homos";
				w.clear();
				return hit;
			};
			for (char ch : s) {
				const auto u = static_cast<unsigned char>(ch);
				if (std::isalpha(u)) {
					w += static_cast<char>(std::tolower(u));
				} else if (word()) {
					return true;
				}
			}
			return word();
		};
		return bad(a) || bad(b);
	}

	uint64_t corpusMix(uint64_t x) {
		x += 0x9E3779B97F4A7C15ULL;
		x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
		x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
		return x ^ (x >> 31);
	}
}

uint16_t BotEngine::chatSitParse(const std::string& s) {
	uint16_t m = 0;
	size_t start = 0;
	while (start <= s.size()) {
		size_t end = s.find('|', start);
		if (end == std::string::npos) end = s.size();
		const std::string tok = botCsvLower(botCsvTrim(s.substr(start, end - start)));
		if (tok == "*") {
			m |= kChatSitStar;
		} else if (!tok.empty()) {
			bool known = false;
			for (size_t b = 0; b < kChatSitCount; b++) {
				if (tok == kSitNames[b]) {
					m |= static_cast<uint16_t>(1u << b);
					known = true;
				}
			}
			if (!known) return 0;
		}
		start = end + 1;
	}
	return m;
}

const char* BotEngine::chatSitName(size_t bit) {
	return bit < kChatSitCount ? kSitNames[bit] : "?";
}

// Simplified from the behaviour branch's chatSituationOf (which reads its BehavCtx and a greet
// window): a PZ tile near the bot's depot / temple POI, else the town (surface, <= 80 tiles from
// the temple, or any PZ), else the wild; + party, + pvp in a fight or skulled outside town.
uint16_t BotEngine::chatSituationOf(const BotState& bot, const std::shared_ptr<Player>& player, uint16_t extra) const {
	if (!player) return kChatSitAny;
	const Position pos = player->getPosition();
	const auto tile = player->getTile();
	const bool pz = tile && tile->hasFlag(TILESTATE_PROTECTIONZONE);
	const BotPOI* poi = bot.currentPOI;
	const bool poiNear = poi != nullptr && poi->pos.z == pos.z && corpusCheb(poi->pos, pos) <= 10;
	uint16_t m = 0;
	bool wild = false;
	if (pz && poiNear && poi->type == POIType::DEPOT) {
		m = CSIT_DEPOT | CSIT_TRADE;
	} else if (pz && poiNear && poi->type == POIType::TEMPLE) {
		m = CSIT_TEMPLE | CSIT_TRADE;
	} else {
		bool town = pz;
		if (!town) {
			if (const auto t = g_game().map.towns.getTown(bot.townId)) {
				town = pos.z <= 7 && corpusCheb(t->getTemplePosition(), pos) <= 80;
			}
		}
		if (town) {
			m = CSIT_IDLE_TOWN | CSIT_TRADE;
		} else {
			wild = true;
			m = player->getParty() ? (CSIT_HUNT | CSIT_PARTY) : CSIT_HUNT;
		}
	}
	if (bot.state == BotAIState::COMBAT || bot.state == BotAIState::FLEEING || bot.state == BotAIState::PK_ATTACK
	    || (wild && player->getSkull() != SKULL_NONE)) {
		m |= CSIT_PVP;
	}
	return static_cast<uint16_t>(m | extra);
}

const BotEngine::HumanCfg& BotEngine::humanCfg() {
	const int64_t now = OTSYS_TIME();
	if (humanCfg_.loadedAt != 0 && now - humanCfg_.loadedAt < 5000) return humanCfg_;
	auto& cm = g_configManager();
	HumanCfg c;
	auto clampI = [](int64_t v, int32_t lo, int32_t hi) { return static_cast<int32_t>(std::clamp<int64_t>(v, lo, hi)); };
	c.languagesRaw = cm.getString(BOT_CHAT_LANGUAGES);
	c.corpus = cm.getBoolean(BOT_CHAT_CORPUS);
	c.logAll = cm.getBoolean(BOT_CHAT_CORPUS_LOG_ALL);
	c.burstPct = clampI(cm.getNumber(BOT_CHAT_BURST_PCT), 0, 95);
	c.burstP50 = clampI(cm.getNumber(BOT_CHAT_BURST_GAP_P50_MS), 300, 60000);
	c.burstP90 = clampI(cm.getNumber(BOT_CHAT_BURST_GAP_P90_MS), c.burstP50, 120000);
	c.replyPct = clampI(cm.getNumber(BOT_CHAT_REPLY_PCT), 0, 100);
	c.replyDecayPct = clampI(cm.getNumber(BOT_CHAT_REPLY_DECAY_PCT), 0, 100);
	c.replyMaxDepth = clampI(cm.getNumber(BOT_CHAT_REPLY_MAX_DEPTH), 0, 12);
	c.replyP50 = clampI(cm.getNumber(BOT_CHAT_REPLY_DELAY_P50_MS), 200, 20000);
	c.replyP90 = clampI(cm.getNumber(BOT_CHAT_REPLY_DELAY_P90_MS), c.replyP50, 30000);
	c.replyPlayerPct = clampI(cm.getNumber(BOT_CHAT_REPLY_PLAYER_PCT), 0, 100);
	// Allowed languages. xx (universal) and en always; "all" = every corpus language.
	c.allowedLangMask = 0x3;
	size_t start = 0;
	const std::string& raw = c.languagesRaw;
	while (start <= raw.size()) {
		const size_t end = raw.find(',', start);
		const std::string code = corpusLangAlias(raw.substr(start, end == std::string::npos ? std::string::npos : end - start));
		if (code == "all") {
			c.allowedLangMask = 0xFFFFFFFFu;
		} else {
			for (size_t i = 0; i < corpusLangCodes_.size() && i < 32; i++) {
				if (corpusLangCodes_[i] == code) c.allowedLangMask |= 1u << i;
			}
		}
		if (end == std::string::npos) break;
		start = end + 1;
	}
	c.loadedAt = now;
	if (humanCfg_.loadedAt == 0 || humanCfg_.languagesRaw != c.languagesRaw || humanCfg_.corpus != c.corpus) {
		std::string allowed;
		for (size_t i = 1; i < corpusLangCodes_.size() && i < 32; i++) {
			if (c.allowedLangMask & (1u << i)) allowed += (allowed.empty() ? "" : ",") + corpusLangCodes_[i];
		}
		botlog::debug("[CHAT_CORPUS] botChatCorpus={} botChatLanguages='{}' -> speak as such: {} (every other bot: English)",
			c.corpus, c.languagesRaw, allowed.empty() ? "-" : allowed);
	}
	humanCfg_ = c;
	return humanCfg_;
}

bool BotEngine::corpusActive() {
	return !corpusLines_.empty() && humanCfg().corpus;
}

void BotEngine::loadChatCorpus() {
	corpusLines_.clear();
	corpusLangCodes_ = { "xx", "en" };
	corpusLangCum_.clear();
	for (auto& p : corpusPools_) p.clear();
	corpusClsWeight_.fill(0);
	corpusPairs_.clear();
	for (auto& row : corpusClsTrans_) row.fill(0);
	pendingCorpusReplies_.clear();
	corpusBots_.clear();
	auto langIndex = [&](const std::string& code) -> uint8_t {
		for (size_t i = 0; i < corpusLangCodes_.size(); i++) {
			if (corpusLangCodes_[i] == code) return static_cast<uint8_t>(i);
		}
		if (corpusLangCodes_.size() >= 32) return 1; // more than the mask holds: count it as English
		corpusLangCodes_.push_back(code);
		return static_cast<uint8_t>(corpusLangCodes_.size() - 1);
	};
	std::unordered_map<int64_t, uint32_t> byId;
	uint32_t banned = 0;
	uint32_t artKept = 0, artWide = 0; // #23: art lines kept / dropped for the client's bubble width
	try {
		const auto t = BotCsvTable::load(std::string(BOT_AUTHORED_DIR) + "/chat_lines.csv",
			{ "id", "class", "lang", "weight", "text", "english" }, { "situation" });
		const bool hasSit = t.hasColumn("situation");
		corpusLines_.reserve(t.rowCount());
		for (size_t i = 0; i < t.rowCount(); i++) {
			CorpusLine l;
			const int32_t cls = corpusClsIndex(botCsvLower(botCsvTrim(t.raw(i, "class"))));
			if (cls < 0) t.fail(i, "class", "unknown class (other laugh question greet bye trade art spam)");
			l.cls = static_cast<uint8_t>(cls);
			const std::string lang = botCsvLower(botCsvTrim(t.raw(i, "lang")));
			if (lang.size() != 2) t.fail(i, "lang", "two-letter ISO code expected");
			l.lang = langIndex(lang);
			l.weight = static_cast<uint32_t>(t.getInt(i, "weight", 1, 100000000));
			l.text = t.raw(i, "text");
			l.english = t.raw(i, "english");
			if (l.english.empty()) t.fail(i, "english", "empty english");
			// Never a slash command, never a line the client would cut.
			while (!l.english.empty() && l.english.front() == '/') l.english.erase(l.english.begin());
			while (!l.text.empty() && l.text.front() == '/') l.text.erase(l.text.begin());
			if (l.english.empty() || l.english.size() > 255 || l.text.size() > 255) continue;
			if (corpusBannedLine(l.text, l.english)) {
				banned++;
				continue;
			}
			l.hasName = l.english.find("%name") != std::string::npos || l.text.find("%name") != std::string::npos;
			l.id = static_cast<uint32_t>(t.getInt(i, "id", 1, 100000000));
			if (l.cls == 6) { // #23 art: a line the client would wrap is a broken figure, never said
				if (std::max(asciiBubblePx(l.english), asciiBubblePx(l.text)) > chatCfg_.asciiMaxPx) {
					artWide++;
					continue;
				}
				l.artMood = asciiMood(l.english);
				artKept++;
			}
			// The situations the line fits; empty = `*`.
			if (hasSit && !botCsvTrim(t.raw(i, "situation")).empty()) {
				l.sit = chatSitParse(t.raw(i, "situation"));
				if (l.sit == 0) t.fail(i, "situation", "unknown situation (idle_town depot temple hunt party pvp trade greet npc react reply *)");
			}
			byId[t.getInt(i, "id", 1, 100000000)] = static_cast<uint32_t>(corpusLines_.size());
			corpusLines_.push_back(std::move(l));
		}
		const auto p = BotCsvTable::load(std::string(BOT_AUTHORED_DIR) + "/chat_pairs.csv", { "prompt", "reply", "count" }, {});
		for (size_t i = 0; i < p.rowCount(); i++) {
			const auto a = byId.find(p.getInt(i, "prompt", 1, 100000000));
			const auto b = byId.find(p.getInt(i, "reply", 1, 100000000));
			if (a == byId.end() || b == byId.end()) continue;
			const auto n = static_cast<uint64_t>(p.getInt(i, "count", 1, 100000000));
			auto& pool = corpusPairs_[a->second];
			pool.idx.push_back(b->second);
			pool.cum.push_back((pool.cum.empty() ? 0 : pool.cum.back()) + n);
			corpusClsTrans_[corpusLines_[a->second].cls][corpusLines_[b->second].cls] += n;
		}
		const auto g = BotCsvTable::load(std::string(BOT_AUTHORED_DIR) + "/chat_langs.csv", { "lang", "speaker_share" }, {});
		std::vector<double> share(32, 0.0);
		for (size_t i = 0; i < g.rowCount(); i++) {
			const uint8_t li = langIndex(botCsvLower(botCsvTrim(g.raw(i, "lang"))));
			char* end = nullptr;
			const double v = std::strtod(g.raw(i, "speaker_share").c_str(), &end);
			if (li > 0 && li < share.size() && std::isfinite(v) && v > 0) share[li] += v;
		}
		corpusLangCum_.assign(corpusLangCodes_.size(), 0.0);
		double acc = 0;
		for (size_t i = 1; i < corpusLangCodes_.size(); i++) {
			acc += share[i];
			corpusLangCum_[i] = acc;
		}
		if (acc <= 0) {
			corpusLangCum_.assign(corpusLangCodes_.size(), 1.0); // no shares: everyone English
			corpusLangCum_[0] = 0;
		}
	} catch (const BotCsvError& e) {
		// Like the phrases.json loader: chat is optional, a bad corpus disables only the corpus
		// (the ambient slot falls back to phrases.json).
		botlog::warn("[CHAT_CORPUS] corpus disabled: {}", e.format());
		corpusLines_.clear();
		corpusPairs_.clear();
		return;
	}
	for (auto& p : corpusPools_) p.assign(corpusLangCodes_.size(), {});
	for (uint32_t i = 0; i < corpusLines_.size(); i++) {
		auto& pool = corpusPools_[corpusLines_[i].cls][corpusLines_[i].lang];
		pool.idx.push_back(i);
		pool.cum.push_back((pool.cum.empty() ? 0 : pool.cum.back()) + corpusLines_[i].weight);
		corpusClsWeight_[corpusLines_[i].cls] += corpusLines_[i].weight;
	}
	// A class with no mined pair row still answers something: talk goes on ("other").
	for (size_t c = 0; c < kCorpusClsCount; c++) {
		uint64_t sum = 0;
		for (auto v : corpusClsTrans_[c]) sum += v;
		if (sum == 0) corpusClsTrans_[c][0] = 1;
	}
	std::string langs;
	for (size_t i = 1; i < corpusLangCodes_.size(); i++) {
		langs += fmt::format("{}{}={:.3f}", langs.empty() ? "" : " ", corpusLangCodes_[i],
			corpusLangCum_[i] - (i > 1 ? corpusLangCum_[i - 1] : 0.0));
	}
	botlog::debug("[CHAT_CORPUS] loaded {} lines, {} prompts with replies, banned_dropped={}, languages {}", corpusLines_.size(),
		corpusPairs_.size(), banned, langs);
	{
		uint32_t moods[4] = {};
		for (const auto& l : corpusLines_) {
			if (l.cls == 6) moods[std::min<uint8_t>(l.artMood, 3)]++;
		}
		botlog::debug("[CHAT_ASCII] loaded art={} dropped_wide={} (>{}px) face={} friendly={} rude={} other={}", artKept, artWide,
			chatCfg_.asciiMaxPx, moods[1], moods[2], moods[3], moods[0]);
	}
	{
		uint32_t tagged = 0, npcOnly = 0;
		for (const auto& l : corpusLines_) {
			if (l.sit != kChatSitStar) tagged++;
			if (l.sit == CSIT_NPC) npcOnly++;
		}
		botlog::debug("[CHAT_SIT] corpus: {} lines with a situation other than *, {} npc-only (never said in public)", tagged, npcOnly);
	}
	humanCfg_.loadedAt = 0; // re-resolve botChatLanguages against this table's language codes
	corpusLastReportAt_ = OTSYS_TIME();
}

BotEngine::CorpusBot& BotEngine::corpusBotFor(uint32_t guid) {
	return corpusBots_[guid];
}

uint8_t BotEngine::corpusLangOf(CorpusBot& cb, uint32_t guid) {
	if (cb.langDrawn) return cb.lang;
	cb.langDrawn = true;
	cb.lang = 1;
	if (corpusLangCum_.size() > 1) {
		const double total = corpusLangCum_.back();
		const double u = (static_cast<double>(corpusMix((static_cast<uint64_t>(guid) << 20) ^ 0x1A46C0DEULL) >> 11) + 0.5)
			* (1.0 / 9007199254740992.0) * total;
		for (size_t i = 1; i < corpusLangCum_.size(); i++) {
			if (u < corpusLangCum_[i]) {
				cb.lang = static_cast<uint8_t>(i);
				break;
			}
		}
	}
	return cb.lang;
}

bool BotEngine::corpusLangAllowed(uint8_t lang) const {
	return lang < 32 && (humanCfg_.allowedLangMask & (1u << lang)) != 0;
}

int32_t BotEngine::corpusPick(uint8_t cls, uint8_t lang, const CorpusBot& cb, uint16_t sit) {
	if (cls >= kCorpusClsCount || corpusPools_[cls].empty()) return -1;
	if (sit != kChatSitAny) {
		// Only lines that fit the bot's situation. Rejection sampling over the class pool (most of
		// the weight fits most places); a class with nothing that fits falls back to class other,
		// so the number of lines said stays the same.
		for (int attempt = 0; attempt < 12; attempt++) {
			const int32_t k = corpusPick(cls, lang, cb, kChatSitAny);
			if (k < 0) break;
			if (corpusLines_[k].sit & sit) return k;
			corpusWin_.offsitRejected++;
		}
		if (cls != 0) {
			corpusWin_.sitFellBack++;
			return corpusPick(0, lang, cb, sit);
		}
		corpusWin_.sitNoFit++;
		return -1;
	}
	const auto& pools = corpusPools_[cls];
	const CorpusPool* own = lang < pools.size() ? &pools[lang] : nullptr;
	const CorpusPool* uni = &pools[0];
	if (own && own->idx.empty()) own = pools.size() > 1 && !pools[1].idx.empty() ? &pools[1] : nullptr; // no such lines: English ones
	const uint64_t wo = own && !own->cum.empty() ? own->cum.back() : 0;
	const uint64_t wu = !uni->cum.empty() ? uni->cum.back() : 0;
	if (wo + wu == 0) return -1;
	int32_t pick = -1;
	for (int attempt = 0; attempt < 4; attempt++) {
		uint64_t r = static_cast<uint64_t>(corpusUnit() * static_cast<double>(wo + wu));
		const CorpusPool* p = r < wo ? own : uni;
		if (r >= wo) r -= wo;
		const auto it = std::upper_bound(p->cum.begin(), p->cum.end(), r);
		pick = static_cast<int32_t>(p->idx[std::min<size_t>(static_cast<size_t>(it - p->cum.begin()), p->idx.size() - 1)]);
		// Anti-repeat: a bot does not say the same uncommon line twice within six lines. The very
		// common ones ("lol", "ok", "?") stay repeatable, as in the corpus.
		if (corpusLines_[pick].weight >= 500) break;
		if (std::find(cb.recentLines.begin(), cb.recentLines.end(), pick) == cb.recentLines.end()) break;
	}
	return pick;
}

int32_t BotEngine::corpusPickReply(int32_t prompt, uint8_t promptCls, uint8_t lang, const CorpusBot& cb, uint16_t sit) {
	if (prompt >= 0) {
		if (const auto it = corpusPairs_.find(static_cast<uint32_t>(prompt)); it != corpusPairs_.end() && !it->second.cum.empty()) {
			// A mined answer to exactly this line, mostly; sometimes any line of the class it calls for.
			if (uniform_random(1, 100) <= 70) {
				const auto& p = it->second;
				const auto r = static_cast<uint64_t>(corpusUnit() * static_cast<double>(p.cum.back()));
				const auto k = std::upper_bound(p.cum.begin(), p.cum.end(), r) - p.cum.begin();
				const auto pick = static_cast<int32_t>(p.idx[std::min<size_t>(static_cast<size_t>(k), p.idx.size() - 1)]);
				// A mined answer that does not fit here gives way to a class pick that does.
				if (sit == kChatSitAny || (corpusLines_[pick].sit & sit)) return pick;
				corpusWin_.offsitRejected++;
			}
		}
	}
	const auto& row = corpusClsTrans_[std::min<size_t>(promptCls, kCorpusClsCount - 1)];
	uint64_t sum = 0;
	for (auto v : row) sum += v;
	uint64_t r = static_cast<uint64_t>(corpusUnit() * static_cast<double>(std::max<uint64_t>(sum, 1)));
	uint8_t cls = 0;
	for (size_t c = 0; c < kCorpusClsCount; c++) {
		if (r < row[c]) {
			cls = static_cast<uint8_t>(c);
			break;
		}
		r -= row[c];
	}
	return corpusPick(cls, lang, cb, sit);
}

bool BotEngine::corpusSayLine(BotState& bot, const std::shared_ptr<Player>& player, CorpusBot& cb, int32_t idx,
                              bool reply, uint32_t replyTo, std::string& why) {
	if (!player || idx < 0 || static_cast<size_t>(idx) >= corpusLines_.size()) {
		why = "no line";
		corpusWin_.refusedOther++;
		return false;
	}
	const auto& cfg = humanCfg();
	const CorpusLine& line = corpusLines_[idx];
	const int64_t now = OTSYS_TIME();
	const Position me = player->getPosition();

	// Observer gate (tryEmitChat's rule): a real player or a cast-watched bot on screen. Nobody to
	// see it = not said.
	if (currentAnchors_.empty()) {
		why = "unobserved";
		corpusWin_.refusedUnobserved++;
		return false;
	}
	bool observed = false;
	uint32_t observerPlayerId = 0;
	std::shared_ptr<Player> nameTarget, nearest;
	int32_t nearestD = 99;
	for (const auto& s : Spectators().find<Player>(me, true)) {
		const auto other = s ? s->getPlayer() : nullptr;
		if (!other || other->getID() == player->getID() || other->isRemoved()) continue;
		if (!other->isBotPlayer()) {
			observed = true;
			if (observerPlayerId == 0) observerPlayerId = other->getID();
		} else if (other->getCastViewerCount() > 0) {
			observed = true;
		}
		if (other->getPosition().z == me.z) {
			const int32_t d = corpusCheb(other->getPosition(), me);
			if (other->getID() == replyTo && d <= 7) nameTarget = other;
			if (d <= 7 && d < nearestD) {
				nearestD = d;
				nearest = other;
			}
		}
	}
	if (!observed) {
		why = "unobserved";
		corpusWin_.refusedUnobserved++;
		return false;
	}
	// Per-player throttle for ambient lines, the phrases.json window (replies are reactive and
	// pass it, as the legacy reactive categories do).
	if (!reply && observerPlayerId != 0) {
		if (const auto it = playerChatThrottle_.find(observerPlayerId); it != playerChatThrottle_.end()) {
			const int32_t window = uniform_random(chatCfg_.playerThrottleMinMs,
				std::max(chatCfg_.playerThrottleMinMs, chatCfg_.playerThrottleMaxMs));
			if (now - it->second < window) {
				why = "throttled";
				corpusWin_.refusedThrottle++;
				return false;
			}
		}
		if (playerChatThrottle_.size() > 512) {
			std::erase_if(playerChatThrottle_, [&](const auto& kv) { return now - kv.second > 10 * 60 * 1000; });
		}
	}

	// #23: an art line also needs every real observer off the figure cooldown and the figure not
	// said by any bot within the dedup window.
	std::string asciiTo;
	if (line.cls == 6) {
		std::string refuse;
		if (!asciiGate(player, idx, now, asciiTo, refuse)) {
			why = "ascii " + refuse;
			corpusWin_.refusedThrottle++;
			return false;
		}
	}

	// Render: the original in the bot's own language when that language may be spoken, else English.
	const uint8_t botLang = corpusLangOf(cb, bot.guid);
	const bool original = !line.text.empty() && line.lang == botLang && corpusLangAllowed(botLang);
	std::string text = original ? line.text : line.english;
	if (line.hasName) {
		const auto who = nameTarget ? nameTarget : nearest;
		if (!who) {
			why = "no one to name";
			corpusWin_.refusedName++;
			return false;
		}
		std::string name = who->getName();
		// How players typed a name: often the first word only, often in lower case.
		if (const size_t sp = name.find(' '); sp != std::string::npos && sp >= 3 && uniform_random(1, 100) <= 50) {
			name = name.substr(0, sp);
		}
		if (uniform_random(1, 100) <= 30) {
			for (auto& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		}
		size_t p = 0;
		while ((p = text.find("%name", p)) != std::string::npos) {
			text.replace(p, 5, name);
			p += name.size();
		}
		corpusWin_.nameFilled++;
	}
	if (text.empty()) {
		why = "empty";
		corpusWin_.refusedOther++;
		return false;
	}
	botSayLocal(player, text);
	if (line.cls == 6) {
		asciiStamp(player, idx, now);
		botlog::debug("[CHAT_ASCII] bot='{}' fig={} lines=1 to='{}' why={} type=say px={} text='{}'", bot.name, line.id,
			asciiTo, reply ? "corpus-reply" : "ambient", asciiBubblePx(text), text);
	}

	bot.lastChatTimeMs = now;
	if (observerPlayerId != 0) playerChatThrottle_[observerPlayerId] = now;
	cb.recentLines[cb.recentNext] = idx;
	cb.recentNext = static_cast<uint8_t>((cb.recentNext + 1) % cb.recentLines.size());
	corpusWin_.said[line.cls]++;
	corpusSaidTotal_++;
	if (original) {
		corpusWin_.original++;
	} else if (line.lang > 1) {
		corpusWin_.translated++;
	}
	if (cfg.logAll || player->hasRealCastViewers() || bot.verboseLog) {
		const uint16_t sitNow = chatSituationOf(bot, player);
		std::string sitTxt;
		for (size_t b = 0; b < kChatSitCount; b++) {
			if (sitNow & (1u << b)) sitTxt += fmt::format("{}{}", sitTxt.empty() ? "" : "|", chatSitName(b));
		}
		botlog::debug("[CHAT_CORPUS] say bot='{}' cls={} lang={}{} reply={} sit={} text='{}'", bot.name,
			kCorpusClsNames[line.cls], corpusLangCodes_[std::min<size_t>(line.lang, corpusLangCodes_.size() - 1)],
			original ? "" : (line.lang > 1 ? "->en" : ""), reply ? 1 : 0, sitTxt, text);
	}
	return true;
}

bool BotEngine::corpusAmbientSay(BotState& bot, const std::shared_ptr<Player>& player) {
	if (!player || !corpusActive()) return false;
	// tryEmitChat's gates for the ambient slot: master chance, the idle bucket's chance (the corpus
	// keeps phrases.json's volume knob), the chattiness-scaled local cooldown.
	const auto& lc = livenessCfg_;
	if (lc.chatMasterChancePct < 100 && uniform_random(1, 100) > lc.chatMasterChancePct) return false;
	if (const auto it = chatCatalog_.find("idle"); it != chatCatalog_.end()) {
		if (it->second.chance == 0 || uniform_random(1, 100) > it->second.chance) return false;
	}
	const int64_t now = OTSYS_TIME();
	const int32_t cdMin = lc.chatCooldownMinMs;
	const int32_t cdMax = lc.chatCooldownMaxMs;
	if (now - bot.lastChatTimeMs < cdMin) return false;
	const int32_t cdEffective = cdMax - ((cdMax - cdMin) * static_cast<int32_t>(bot.chattyness()) / 15);
	if (now - bot.lastChatTimeMs < cdEffective && uniform_random(1, 100) > 30) return false;
	if (currentAnchors_.empty()) return false; // nobody can see it: skip the pick

	BotCostScope costScope(BCB_CHAT);
	// The class, by its corpus weight (what share of real local lines it is).
	uint64_t total = 0;
	for (auto w : corpusClsWeight_) total += w;
	if (total == 0) return false;
	uint64_t r = static_cast<uint64_t>(corpusUnit() * static_cast<double>(total));
	uint8_t cls = 0;
	for (size_t c = 0; c < kCorpusClsCount; c++) {
		if (r < corpusClsWeight_[c]) {
			cls = static_cast<uint8_t>(c);
			break;
		}
		r -= corpusClsWeight_[c];
	}
	CorpusBot& cb = corpusBotFor(bot.guid);
	const uint8_t lang = corpusLangOf(cb, bot.guid);
	const uint16_t sit = chatSituationOf(bot, player);
	int32_t idx = -1;
	for (int attempt = 0; attempt < 3; attempt++) {
		idx = corpusPick(cls, lang, cb, sit);
		if (idx < 0) break;
		if (!corpusLines_[idx].hasName) break;
		// A %name line needs someone to address; the say refuses it if nobody is near, so half the
		// time prefer another line over silence.
		if (attempt < 2 && uniform_random(1, 100) <= 50) continue;
		break;
	}
	if (idx < 0) return false;
	std::string why;
	if (!corpusSayLine(bot, player, cb, idx, false, 0, why)) return false;
	const auto& cfg = humanCfg();
	// A burst: the same bot follows up after a human chat gap.
	if (cfg.burstPct > 0 && uniform_random(1, 100) <= cfg.burstPct) {
		pendingCorpusReplies_.push_back({ now + corpusLogNormalMs(cfg.burstP50, cfg.burstP90, 600, 30000), bot.guid,
			player->getID(), idx, corpusLines_[idx].cls, 0, player->getPosition() });
	}
	corpusOfferReply(&bot, player->getID(), player->getPosition(), idx, corpusLines_[idx].cls, 1);
	return true;
}

void BotEngine::corpusOfferReply(BotState* speakerBot, uint32_t speakerId, const Position& at, int32_t prompt,
                                 uint8_t promptCls, uint8_t depth) {
	if (!corpusActive()) return;
	const auto& cfg = humanCfg();
	if (depth > cfg.replyMaxDepth) return;
	int32_t pct = speakerBot ? cfg.replyPct : cfg.replyPlayerPct;
	for (int d = 1; d < depth; d++) pct = pct * cfg.replyDecayPct / 100;
	if (pct <= 0 || uniform_random(1, 100) > pct) return;
	for (const auto& r : pendingCorpusReplies_) {
		if (r.speakerId == speakerId && r.depth > 0) return; // one answer in flight per speaker
	}
	std::vector<BotState*> cands;
	for (auto& b : bots_) {
		if (&b == speakerBot || !b.active || b.hibernated) continue;
		if (!inSayEarshot(b.currentPos, at)) continue;
		if (localReplyEligibility(b) == ReplyEligibility::No) continue;
		bool busy = false;
		for (const auto& r : pendingCorpusReplies_) {
			if (r.botGuid == b.guid) {
				busy = true;
				break;
			}
		}
		if (!busy) cands.push_back(&b);
	}
	if (cands.empty()) return;
	BotState* who = cands[uniform_random(0, static_cast<int32_t>(cands.size()) - 1)];
	const size_t len = prompt >= 0 ? corpusLines_[prompt].english.size() : 12;
	const int64_t delay = corpusLogNormalMs(cfg.replyP50, cfg.replyP90, 400, 12000) + static_cast<int64_t>(30 * std::min<size_t>(len, 80));
	pendingCorpusReplies_.push_back({ OTSYS_TIME() + delay, who->guid, speakerId, prompt, promptCls, depth, at });
	corpusWin_.replyQueued++;
}

void BotEngine::processCorpusReplies(int64_t now) {
	if (corpusLastReportAt_ != 0 && now - corpusLastReportAt_ >= 10 * 60 * 1000) {
		corpusLastReportAt_ = now;
		if (!corpusLines_.empty()) botlog::debug("[CHAT_CORPUS] 10min {}", corpusStatusText());
		corpusWin_ = CorpusCounters {};
	}
	if (pendingCorpusReplies_.empty()) return;
	std::vector<PendingCorpusReply> due;
	std::erase_if(pendingCorpusReplies_, [&](const PendingCorpusReply& r) {
		if (now < r.fireAt) return false;
		due.push_back(r);
		return true;
	});
	for (const auto& r : due) {
		BotState* bot = getBotState(r.botGuid);
		const auto player = bot && bot->active && !bot->hibernated ? bot->getPlayer() : nullptr;
		if (!player || player->isRemoved() || localReplyEligibility(*bot) == ReplyEligibility::No || !corpusActive()) {
			corpusWin_.replyDropped++;
			continue;
		}
		CorpusBot& cb = corpusBotFor(bot->guid);
		std::string why;
		if (r.depth == 0) {
			// Burst: the bot's own next line, of the class that tends to follow its last one.
			const int32_t idx = corpusPickReply(-1, r.promptCls, corpusLangOf(cb, bot->guid), cb, chatSituationOf(*bot, player));
			if (corpusSayLine(*bot, player, cb, idx, true, 0, why)) {
				corpusWin_.bursts++;
				corpusOfferReply(bot, player->getID(), player->getPosition(), idx, corpusLines_[idx].cls, 1);
			}
			continue;
		}
		Position speakerAt = r.speakerPos;
		if (const auto sp = g_game().getCreatureByID(r.speakerId)) speakerAt = sp->getPosition();
		if (!inSayEarshot(player->getPosition(), speakerAt)) {
			corpusWin_.replyDropped++;
			continue;
		}
		// The answer fits where the bot stands; it may be an answer ("yes"), and an answer to a
		// greeting may greet back.
		const uint16_t sit = chatSituationOf(*bot, player,
			static_cast<uint16_t>(CSIT_REPLY | ((r.promptCls == 3 || r.promptCls == 4) ? CSIT_GREET : 0)));
		const int32_t idx = corpusPickReply(r.prompt, r.promptCls, corpusLangOf(cb, bot->guid), cb, sit);
		// A standing bot answering often turns to the one it answers.
		if (player->listWalkDir.empty() && uniform_random(1, 100) <= 50) {
			const Direction face = getDirectionTo(player->getPosition(), speakerAt);
			if (face != player->getDirection() && face <= DIRECTION_WEST) {
				botTurn(player, face);
			}
		}
		if (!corpusSayLine(*bot, player, cb, idx, true, r.speakerId, why)) {
			corpusWin_.replyDropped++;
			continue;
		}
		corpusWin_.replySaid++;
		corpusOfferReply(bot, player->getID(), player->getPosition(), idx, corpusLines_[idx].cls, static_cast<uint8_t>(r.depth + 1));
	}
}

std::string BotEngine::corpusStatusText() const {
	const auto& w = corpusWin_;
	std::string cls;
	uint32_t said = 0;
	for (size_t c = 0; c < kCorpusClsCount; c++) {
		cls += fmt::format(" {}={}", kCorpusClsNames[c], w.said[c]);
		said += w.said[c];
	}
	return fmt::format("said={} total={} by class:{} bursts={} replies queued={} said={} dropped={} original={} translated={} "
		"nameFilled={} refused unobserved={} throttle={} name={} other={} sit offsit={} fellBack={} noFit={} pending={}",
		said, corpusSaidTotal_, cls, w.bursts, w.replyQueued, w.replySaid, w.replyDropped, w.original, w.translated,
		w.nameFilled, w.refusedUnobserved, w.refusedThrottle, w.refusedName, w.refusedOther, w.offsitRejected,
		w.sitFellBack, w.sitNoFit, pendingCorpusReplies_.size());
}

// ============================================================================
// #23 ASCII art in local chat: gate, stamp, reactive figures
// ============================================================================
//
// The figures are the corpus "art" class (chat_lines.csv, mined from real players), so every
// figure is ONE say: a real player can't type a newline (the client's input is one line, and
// ProtocolGame::parseSay drops anything over 255 chars), so mined art is single-line emoticon art.
// No multi-say pacing is needed or done. Limits enforced: the loader drops art wider than the
// client's 275 px bubble wrap (asciiMaxPx); this gate adds one figure per real observer per
// 15-30 min, cross-bot dedup per figure, and the observer gate. Journal: [CHAT_ASCII].

bool BotEngine::asciiGate(const std::shared_ptr<Player>& player, int32_t idx, int64_t now, std::string& to, std::string& refuse) {
	if (!chatCfg_.asciiEnabled) {
		refuse = "disabled";
		return false;
	}
	if (!player || idx < 0 || static_cast<size_t>(idx) >= corpusLines_.size()) {
		refuse = "no-line";
		return false;
	}
	if (chatCfg_.asciiDedupWindowMs > 0) {
		if (const auto it = asciiRecent_.find(static_cast<uint32_t>(idx)); it != asciiRecent_.end()
		    && now - it->second < chatCfg_.asciiDedupWindowMs) {
			refuse = "dedup";
			return false;
		}
	}
	bool observed = player->getCastViewerCount() > 0;
	for (const auto& s : Spectators().find<Player>(player->getPosition(), true)) {
		const auto other = s ? s->getPlayer() : nullptr;
		if (!other || other->getID() == player->getID() || other->isRemoved()) continue;
		if (other->isBotPlayer()) {
			if (other->getCastViewerCount() > 0) observed = true;
			continue;
		}
		observed = true;
		if (to.empty()) to = other->getName();
		if (const auto it = asciiObserverNext_.find(other->getID()); it != asciiObserverNext_.end() && now < it->second) {
			refuse = fmt::format("cooldown(to='{}' left={}s)", other->getName(), (it->second - now) / 1000);
			return false;
		}
	}
	if (!observed) {
		refuse = "unobserved";
		return false;
	}
	return true;
}

void BotEngine::asciiStamp(const std::shared_ptr<Player>& player, int32_t idx, int64_t now) {
	if (!player) return;
	asciiRecent_[static_cast<uint32_t>(idx)] = now;
	for (const auto& s : Spectators().find<Player>(player->getPosition(), true)) {
		const auto other = s ? s->getPlayer() : nullptr;
		if (!other || other->isBotPlayer() || other->isRemoved()) continue;
		asciiObserverNext_[other->getID()] = now + uniform_random(chatCfg_.asciiObserverCooldownMinMs,
			std::max(chatCfg_.asciiObserverCooldownMinMs, chatCfg_.asciiObserverCooldownMaxMs));
	}
	if (asciiObserverNext_.size() > 512) {
		std::erase_if(asciiObserverNext_, [&](const auto& kv) { return kv.second <= now; });
	}
	if (asciiRecent_.size() > 512) {
		std::erase_if(asciiRecent_, [&](const auto& kv) { return now - kv.second >= chatCfg_.asciiDedupWindowMs; });
	}
}

// mood 2 = friendly (friendly or plain-face figures), 3 = rude. Weighted by corpus weight; figures
// in the cross-bot dedup window and %name lines are skipped. -1 = none fits.
int32_t BotEngine::asciiPickByMood(uint8_t mood) const {
	const int64_t now = OTSYS_TIME();
	uint64_t total = 0;
	std::vector<std::pair<uint32_t, uint64_t>> cands;
	for (uint32_t i = 0; i < corpusLines_.size(); i++) {
		const auto& l = corpusLines_[i];
		if (l.cls != 6 || l.hasName) continue;
		const bool fits = mood == 3 ? l.artMood == 3 : (l.artMood == 2 || l.artMood == 1);
		if (!fits) continue;
		if (const auto it = asciiRecent_.find(i); it != asciiRecent_.end() && now - it->second < chatCfg_.asciiDedupWindowMs) continue;
		total += std::max<uint32_t>(l.weight, 1);
		cands.emplace_back(i, total);
	}
	if (cands.empty()) return -1;
	const auto r = static_cast<uint64_t>(uniform_random(0, static_cast<int32_t>(std::min<uint64_t>(total - 1, INT32_MAX))));
	for (const auto& [i, cum] : cands) {
		if (r < cum) return static_cast<int32_t>(i);
	}
	return static_cast<int32_t>(cands.back().first);
}

void BotEngine::asciiQueue(BotState& bot, uint32_t playerId, uint8_t mood, const char* why, int64_t now) {
	if (!chatCfg_.asciiEnabled || corpusLines_.empty() || !humanCfg().corpus) return;
	for (const auto& p : pendingAscii_) {
		if (p.playerId == playerId || p.botGuid == bot.guid) return; // one figure in flight per player / bot
	}
	// A player still on the figure cooldown gets nothing: don't queue a figure the gate refuses.
	if (const auto it = asciiObserverNext_.find(playerId); it != asciiObserverNext_.end() && now < it->second) return;
	pendingAscii_.push_back({ now + uniform_random(chatCfg_.asciiDelayMinMs, chatCfg_.asciiDelayMaxMs), bot.guid, playerId, mood, why });
}

void BotEngine::processPendingAscii(int64_t now) {
	if (pendingAscii_.empty()) return;
	for (auto it = pendingAscii_.begin(); it != pendingAscii_.end();) {
		if (now < it->fireAtMs) {
			++it;
			continue;
		}
		const PendingAscii p = *it;
		it = pendingAscii_.erase(it);
		const auto botPlayer = g_game().getPlayerByGUID(p.botGuid);
		const auto target = g_game().getCreatureByID(p.playerId);
		const auto targetPlayer = target ? target->getPlayer() : nullptr;
		BotState* bot = getBotState(p.botGuid);
		auto refuseLog = [&](const std::string& reason) {
			if (now - s_lastAsciiRefuseLogMs < 1000) return;
			s_lastAsciiRefuseLogMs = now;
			botlog::debug("[CHAT_ASCII] refused guid={} why={} reason={}", p.botGuid, p.why, reason);
		};
		if (!bot || !botPlayer || botPlayer->isRemoved() || !targetPlayer || targetPlayer->isRemoved()) {
			refuseLog("gone");
			continue;
		}
		if (localReplyEligibility(*bot) == ReplyEligibility::No) {
			refuseLog("busy");
			continue;
		}
		if (!inSayEarshot(botPlayer->getPosition(), targetPlayer->getPosition())) {
			refuseLog("out-of-earshot");
			continue;
		}
		const int32_t idx = asciiPickByMood(p.mood);
		if (idx < 0) {
			refuseLog("no-figure");
			continue;
		}
		std::string to, refuse;
		if (!asciiGate(botPlayer, idx, now, to, refuse)) {
			refuseLog(refuse);
			continue;
		}
		const CorpusLine& line = corpusLines_[idx];
		botSayLocal(botPlayer, line.english);
		asciiStamp(botPlayer, idx, now);
		bot->lastChatTimeMs = now;
		playerChatThrottle_[p.playerId] = now;
		botlog::debug("[CHAT_ASCII] bot='{}' fig={} lines=1 to='{}' why={} type=say px={} text='{}'", bot->name, line.id,
			targetPlayer->getName(), p.why, asciiBubblePx(line.english), line.english);
	}
}
