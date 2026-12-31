/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_engine.cpp — bot lifecycle: registration, activation, hibernation/wake,
// spawn-claim, population scheduling, liveness diagnostics, state persistence and
// the .so factory functions.
//
// BOT_NAV_REALISM Phase 11: the shared includes / types / class declaration now
// live in bot_engine_impl.hpp so the engine can span multiple translation units
// that still link into the single hot-reloadable libbot_engine.so. The chat
// subsystem lives in bot_chat.cpp.
//
// Phase 12 split this file again — what used to be "lifecycle, tick, virtual sim,
// combat/PvP" is now four TUs: the tick loop and v2 virtual simulator moved to
// bot_tick.cpp, combat/spells/PvP/gang-PK to bot_combat.cpp, the debug stream and
// cast-chat status text to bot_debug.cpp, and the static data tables to
// bot_data.cpp (which already owned the DB/config loaders).
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"
#include "game/zones/world_areas.hpp"
#include "server/network/protocol/protocolstatus.hpp" // #482: process start (boot warm start window)
#include "game/scheduling/save_manager.hpp" // #423: a hibernating bot's save goes through the save queue

// A persisted task older than this is never restored (#47 review). Rows of bots outside the
// startup population survive boot since #47, so without an age limit a crash, or a later raise
// of botPlayersOnline, could resume a hunt saved days ago. `saved_at` is set by the column
// default on insert and refreshed by every upsert; the 24_bot_state_persistence_saved_at part of
// database/bots/crystal_bots.sql adds it to an existing table and MUST run before this engine does.
static constexpr const char* BOT_PERSIST_FRESH_SQL = "`saved_at` >= NOW() - INTERVAL 24 HOUR";

// #250: a support of an autonomous party hunt (awake or virtual). Saved with ai_state=PARTY so the
// restore can tell it was left in its party's spawn -- the party maps themselves are never persisted.
static bool botSavesAsPartyOrphan(const BotState& bot) {
	return bot.state == BotAIState::PARTY && bot.partyHuntId > 0 && !bot.isPartyHuntLeader;
}

// #423: see BotSaveFp. A few hundred items at most: microseconds, once per hibernate / deactivate.
// #434: seeded items (BotEngine::saveSeededItem) are left out of `items`, and both hashes run over the
// sorted keys, so moving an item inside the bag is not a change either.
static BotSaveFp botSaveFingerprint(const std::shared_ptr<Player>& player) {
	BotSaveFp fp;
	fp.bank = player->getBankBalance();
	fp.exp = player->getExperience();
	fp.saveFailed = player->isLastSaveFailed();
	std::vector<uint32_t> all;
	for (const auto& item : player->getAllInventoryItems(false, false)) {
		if (item) {
			const uint32_t key = (static_cast<uint32_t>(item->getID()) << 16) | item->getSubType();
			all.push_back(key);
			if (!BotEngine::saveSeededItem(item->getID())) {
				fp.itemKeys.push_back(key);
			}
		}
	}
	const auto hashKeys = [](std::vector<uint32_t>& keys) {
		std::sort(keys.begin(), keys.end());
		uint64_t h = 1469598103934665603ULL; // FNV-1a over the sorted keys
		for (const uint32_t k : keys) {
			h ^= k;
			h *= 1099511628211ULL;
		}
		return h;
	};
	fp.itemsAll = hashKeys(all);
	fp.items = hashKeys(fp.itemKeys);
	return fp;
}

// Bit set of what changed since the last known save: 1 bank, 2 exp, 4 items; 8 = no baseline (or the async
// save it was taken for failed: the hibernate path moves the baseline before that save has run).
// #434: a clean result whose bag still changed (seeded items only) counts as s_botSave60sSeededOnly.
static uint8_t botSaveDirty(uint32_t guid, const BotSaveFp& fp, bool countSeeded = false) {
	const auto it = s_botSavedFp.find(guid);
	if (it == s_botSavedFp.end() || fp.saveFailed) {
		return 8;
	}
	const uint8_t dirty = static_cast<uint8_t>((it->second.bank != fp.bank ? 1 : 0) | (it->second.exp != fp.exp ? 2 : 0)
		| (it->second.items != fp.items ? 4 : 0));
	if (countSeeded && dirty == 0 && it->second.itemsAll != fp.itemsAll) {
		s_botSave60sSeededOnly++;
	}
	return dirty;
}

// #434: what the bag gained (+) and lost (-) since the last known save, seeded items excluded:
// `+3031:50,-3035:1` (id:count-or-charges), at most 8 entries then `,+N more`. Both lists are sorted.
static std::string botSaveItemsDiff(uint32_t guid, const BotSaveFp& fp) {
	const auto it = s_botSavedFp.find(guid);
	if (it == s_botSavedFp.end()) {
		return "?";
	}
	const auto& a = it->second.itemKeys;
	const auto& b = fp.itemKeys;
	std::string out;
	uint32_t shown = 0, more = 0;
	const auto add = [&](char sign, uint32_t key) {
		if (shown >= 8) {
			more++;
			return;
		}
		out += fmt::format("{}{}{}:{}", out.empty() ? "" : ",", sign, key >> 16, key & 0xFFFF);
		shown++;
	};
	size_t i = 0, j = 0;
	while (i < a.size() || j < b.size()) {
		if (j >= b.size() || (i < a.size() && a[i] < b[j])) {
			add('-', a[i++]);
		} else if (i >= a.size() || b[j] < a[i]) {
			add('+', b[j++]);
		} else {
			i++;
			j++;
		}
	}
	if (more > 0) {
		out += fmt::format(",+{} more", more);
	}
	return out.empty() ? "order" : out;
}

// " items=<diff>" when the items part is dirty, else "" (the [BOT_SAVE] lines append it).
static std::string botSaveItemsTag(uint32_t guid, const BotSaveFp& fp, uint8_t dirty) {
	return (dirty & 4) != 0 && (dirty & 8) == 0 ? " items=" + botSaveItemsDiff(guid, fp) : std::string();
}

static std::string botSaveWhy(uint8_t dirty) {
	if (dirty & 8) {
		return "no-baseline";
	}
	std::string why;
	const auto add = [&why](const char* part) {
		if (!why.empty()) {
			why += '+';
		}
		why += part;
	};
	if (dirty & 1) add("bank");
	if (dirty & 2) add("exp");
	if (dirty & 4) add("items");
	return why;
}

// #423: a synchronous save of a bot Player that is leaving memory (deactivate, shutdown) -- the same
// call a real player's logout makes with toggleSaveAsync off. The async queue cannot take these: it
// holds only a weak_ptr, and the Player is gone by the time a worker runs. Returns the time it took.
static uint64_t botSaveNow(const std::shared_ptr<Player>& player, bool& ok) {
	const uint64_t t0 = botMonoUs();
	{
		Player::PlayerLock lock(player);
		ok = IOLoginData::savePlayer(player);
	}
	return botMonoUs() - t0;
}

// PARTY_HUNT lifecycle coupling (2026-06-14): mirror of s_inPartyCascade for the HIBERNATE
// side. hibernateBot blocks an independent (non-leader) party member from hibernating on its
// own — a support's lifecycle must follow its leader (leader hibernate → whole-team cascade;
// leader wake → whole-team wake). But the leader cascade itself hibernates members by calling
// hibernateBot(memberGuid) recursively, which would hit that very block. This flag is set
// (RAII) around the cascade loop so the recursive member-hibernate calls bypass the block.
static thread_local bool s_inPartyHibernateCascade = false;
// Phase B: last [DENSITY] periodic-summary timestamp. 60s cadence.
static int64_t s_lastDensityPeriodicLogMs = 0;
// Per-bot last city route source POI (for accurate triedRouteSources tracking)
// Per-bot route waypoint stuck detection: tracks {waypoint index, start time}
// Per-bot route progress tracking: tracks {last-advanced waypoint index, timestamp of last advance}
// Used for 5-minute stuck safety valve — if no waypoint progress, bot is suspended




// ---- BOT_NAV_REALISM Phase 8 increment 3: teleport-fallback KPI ----
// Every bot teleport is a moment the bot does something a real player cannot. Counting them by the
// enclosing function (via __func__, so a manual tag can never drift out of date) establishes the
// baseline increment 4 is measured against, and shows which classes actually fire in practice.
// Pure instrumentation — behavior unchanged. The comma operator preserves internalTeleport's
// return value, so call sites that check it are unaffected.




// BOT_NAV_REALISM Phase 8 telemetry: multi-hop city routes served + summed leg count (the 5-min
// summary reports the mean). Each multi-hop route served is one teleport fallback avoided.
// Declared here (not next to the graph helpers further down) because tick() reads them.






// ---- LEAVING phase / TRAVEL_TO timers live in bot_engine_impl.hpp (shared by modules) ----

static constexpr int64_t LEAVING_WP_STUCK_MS = 30000;    // 30s max per waypoint

// ---- Party system state (stored outside BotState to avoid ABI change) ----


// ---- Autonomous party hunt system ----
// Party hunt roles
static constexpr uint8_t PARTY_ROLE_NONE       = 0;


static constexpr int32_t PARTY_HUNT_MAX_DEATHS = 3;            // dissolve after 3 party deaths with 0 kills
[[maybe_unused]] static constexpr int32_t PARTY_HUNT_AOE_MIN_IMPROVEMENT = 30;  // P8: retired (cast-in-place); kept for reference





// Personality mid-walk pause display info (outside BotState to avoid ABI change).
// guid → {startMs, durationMs}. Lifecycle is anchored to bot.pendingWalkPauseEventId:
// written when a pause is scheduled, erased everywhere that field returns to 0. The
// display gate in buildStatusDetail checks pendingWalkPauseEventId != 0 first, so a
// residual leaked entry (bounded ≤1/guid) can never render a phantom pause.

static int64_t s_lastProxPeriodicLogMs = 0;  // 60s [PROXBIAS] summary timer

// ---- Keep-distance retreat cooldown ----

// SEWER_ITEM_ID / SHOVEL_HOLE_IDS / ROPE_SPOT_IDS hoisted to bot_engine_impl.hpp
// (TRUE MULTI-FLOOR: shared with the portal-graph builder in bot_zgraph.cpp).

static constexpr uint16_t PICKAXE_ITEM_ID = 3456;


// ============================================================================
// Bot registration and lifecycle
// ============================================================================

void BotEngine::registerBot(const std::shared_ptr<Player>& player) {
	if (!player) return;

	// PERF STRESS HARNESS backstop. A probe flag lives on the Player and survives /cavebot
	// reload, but s_probeBots does not -- a fresh engine would have no record of the flag and
	// could never clear it, leaving a permanent fake observer holding its neighbours awake.
	// Every registration path funnels through here, so clearing it here closes that leak for
	// good. The harness re-arms its probes explicitly after a reload.
	player->setSyntheticCastViewers(0);

	uint32_t guid = player->getGUID();
	auto it = guidToIndex_.find(guid);
	if (it != guidToIndex_.end()) {
		bots_[it->second].playerRef = player;
		// #346: re-registration (a re-materialised Player, a reload) reads the level again.
		syncBotLevel(bots_[it->second], *player, "register");
		if (guildPhase_ == GuildPhase::APPLYING || guildPhase_ == GuildPhase::DONE) {
			applyBotGuild(player); // #78: a re-materialised Player gets its bot guild at once
		}
		botGuildOnlineSync(player, "register"); // #435 (a reload re-registers: idempotent)
		return;
	}

	// #423: a first registration is a boot load straight from the DB, so this is what the DB holds.
	// (After a /cavebot reload it is whatever the live Player holds; anything unsaved from before the
	// reload then waits for the bot's next change, whose save writes the whole Player.)
	s_botSavedFp[guid] = botSaveFingerprint(player);

	BotState bot;
	bot.guid = guid;
	bot.name = player->getName();
	bot.playerRef = player;
	bot.active = false;
	bot.state = BotAIState::INACTIVE;
	bot.vocationId = static_cast<uint8_t>(player->getVocationId());
	bot.cachedLevel = static_cast<uint32_t>(player->getLevel());
	bot.townId = 0;
	bot.resident = residentAccountId_ != 0 && player->getAccountId() == residentAccountId_;
	if (bot.resident) {
		rememberResident(bot, player);
	}

	// BOT_LIVENESS_PACK Phase B: derive 16-bit personality seed from a proper hash
	// mix of guid + server-start epoch. Naive (guid << 32) | epoch would correlate
	// across sequential guids in the bot account range — use a 64-bit golden-ratio
	// multiplier and high-bit fold. Per-restart freshness comes entirely from the
	// epoch mix-in. Seed is in-memory only; never persisted.
	static const int64_t s_serverStartEpoch = OTSYS_TIME();
	const uint64_t mixed = (static_cast<uint64_t>(guid) * 0x9E3779B97F4A7C15ULL)
	                       ^ static_cast<uint64_t>(s_serverStartEpoch);
	bot.personalitySeed = static_cast<uint16_t>((mixed >> 16) ^ (mixed >> 32));

	// BOT_LIVENESS_PACK Phase C.8 — STAGGER FIX (hotfix after 100% CPU at boot):
	// At 500 bots × all-zero timers, every dwell-tick after activation fired chat
	// emits in unison, each fanning out to ~500 channel subscribers = ~60k packet
	// sends in 1 second → 42s GAP_SLOW. Initialize per-bot timers to a random
	// offset across the full interval window so the first emit per bot is
	// uniformly distributed in time, not bursting at boot.
	const int64_t now0 = OTSYS_TIME();
	bot.nextWorldChatTime   = now0 + uniform_random(0, static_cast<int32_t>(g_configManager().getNumber(BOT_WORLD_CHAT_INTERVAL_MAX_MS)));
	bot.nextAdvertisingTime = now0 + uniform_random(0, static_cast<int32_t>(g_configManager().getNumber(BOT_ADVERTISING_INTERVAL_MAX_MS)));
	bot.fidgetStationarySince = 0;
	bot.fidgetRolledThisStop  = false;
	bot.fidgetDroppedThisWake = false;
	bot.nextTurnInPlaceTime = now0 + uniform_random(0, 30000);

	// Channel auto-join (Phase C.8). HOTFIX: gate by chattyness — only bots in
	// the top ~25% subscribe. At 500 bots that's ~125 subscribers per channel
	// instead of 500, reducing fanout 4×. Bots that don't subscribe also won't
	// emit because tryEmitChat -> g_chat().talkToChannel -> ChatChannel::talk()
	// fails the membership check (returns silently). Net: fewer broadcasters +
	// fewer recipients, same per-bot semantics for the chatty subset.
	if (bot.chattyness() >= 12 && !bot.resident) {  // 12..15 of 0..15 = ~25%
		g_chat().addUserToChannel(player, /*World Chat*/ 3);
		g_chat().addUserToChannel(player, /*Advertising*/ 5);
	}

	size_t index = bots_.size();
	bots_.push_back(std::move(bot));
	guidToIndex_[guid] = index;

	bots_[index].currentPos = player->getPosition();

	botlog::debug("[BotEngine] Registered bot '{}' (guid={}, voc={})",
		player->getName(), guid, bots_[index].vocationId);
	if (guildPhase_ == GuildPhase::APPLYING || guildPhase_ == GuildPhase::DONE) {
		applyBotGuild(player); // #78: registered after the reconcile -> its bot guild now
	}
	botGuildOnlineSync(player, "register"); // #435: the stock guild list never sees a bot's login

	// Surface "loaded in engine" to the PHP @cast list (out-of-process via MySQL).
	// Independent of hibernation state and the botPlayersShowAsOnline config flag —
	// see data-otservbr-global/migrations/60.lua for the table contract.
	g_botDatabaseTasks().execute(fmt::format(
		"INSERT IGNORE INTO `bot_active_players` (`player_id`) VALUES ({})", guid));
}

void BotEngine::unregisterBot(uint32_t guid) {
	auto it = guidToIndex_.find(guid);
	if (it == guidToIndex_.end()) return;
	audClearFirstActPending(guid); // #125 review
	forgetResident(guid);
	if (const auto p = bots_[it->second].getPlayer()) {
		botGuildOnlineSync(p, "unregister"); // #435: no-op while it is still in the game (a logout then removes it)
	}
	// A pending mid-walk pause is a dispatcher Task whose lambda lives in this .so. Once the
	// bot leaves bots_, cancelPendingDispatcherEvents (the reload drain) can no longer see it,
	// so a later dlclose would leave it to fire into unmapped code (#60).
	if (auto& event = bots_[it->second].pendingWalkPauseEventId; event != 0) {
		g_dispatcher().stopEvent(event);
		event = 0;
	}

	// BOT_LURE_KITE hygiene. Correctness does NOT depend on this — both features
	// re-validate their own gate every tick and self-clear (beginHuntPhase is
	// explicitly not a funnel). This just keeps stale entries from lingering.
	clearLureKiteStateFull(guid);

	// Fix #2: remove bot from all channel `users` maps BEFORE dropping the hibernation
	// pool ref. ChatChannel::users holds shared_ptr<Player>, so without this the Player
	// object lingers as a refcounted ghost in channel maps even after unregister. Most
	// visible on /cavebot reload (500 bots unregistered → 500 leaked Player refs in
	// channels 3 + 5 + cast + any others). Bounded but accumulates across reload cycles.
	if (auto player = it != guidToIndex_.end() ? bots_[it->second].playerRef.lock() : nullptr) {
		g_chat().removeUserFromAllChannels(player);
	} else if (auto pooled = hibernationPool_.find(guid); pooled != hibernationPool_.end() && pooled->second) {
		g_chat().removeUserFromAllChannels(pooled->second);
	}

	// Drop hibernation pool ref so the Player destructor fires when this bot is unregistered.
	hibernationPool_.erase(guid);
	g_botPositionStore().setHibernated(guid, false); // #284

	size_t index = it->second;
	size_t lastIndex = bots_.size() - 1;
	if (index != lastIndex) {
		std::swap(bots_[index], bots_[lastIndex]);
		guidToIndex_[bots_[index].guid] = index;
	}
	bots_.pop_back();
	guidToIndex_.erase(it);

	// The mid-walk pause lambda keys off guidToIndex_, which we just dropped — it will
	// early-return without erasing walkPauseInfo_, so clean it up here to avoid a leak
	// (and a stale entry surviving guid reuse).
	walkPauseInfo_.erase(guid);
	s_walkObsPending.erase(guid); // #120
	clearWalkDesync(guid);        // #144
	botMoveForget(guid);          // #198
	s_walkObsNextCheckMs.erase(guid);
	// Same reasoning for the mount roll: unregisterBot is the only path that retires a guid
	// outright, so without this the map would outlive its bots and a reused guid would
	// inherit a stranger's mount intent (and its re-roll throttle).
	botMountWants_.erase(guid);

	// Mirror to bot_active_players (see registerBot). Async so /cavebot reload
	// unregistering 200 bots doesn't stall the dispatcher on sync DB writes.
	g_botDatabaseTasks().execute(fmt::format(
		"DELETE FROM `bot_active_players` WHERE `player_id` = {}", guid));
}

// Shared helper: load Player from DB by name and place in world. Used by both
// activateBot (true-offline reload path) and wakeBot (hibernation wake path).
// On success, bot.playerRef is updated and the new Player is returned.
std::shared_ptr<Player> BotEngine::materializePlayerFromDb(BotState &bot, bool staged) {
	if (bot.name.empty()) return nullptr;

	// #50: allocated by the executable. A make_shared here would give the control block a vptr
	// into this library, and an awake bot outlives a /cavebot reload in the game world.
	auto newPlayer = botHostMakePlayer();
	// Same reason as Game.loadBotPlayer: flag before the load so the badge/title/cyclopedia
	// skip applies. This is the hibernation-pool-miss path, which is the HOT one -- it runs on
	// every wake that cannot be served from the pool.
	newPlayer->setBotPlayer(true);
	if (!IOLoginData::loadPlayerByName(newPlayer, bot.name, false)) {
		botlog::warn("[BotEngine] materializePlayerFromDb: failed to reload '{}' from DB", bot.name);
		return nullptr;
	}
	newPlayer->setBotPlayer(true);
	newPlayer->setOnline(true);
	newPlayer->initBotBaseSpeed();
	newPlayer->setChaseMode(true);
	newPlayer->setSecureMode(true);

	static constexpr Position INACTIVE_POS { 31970, 32283, 7 };
	Position loginPos = newPlayer->getLoginPosition();
	bool hasRealLoginPos = !staged && loginPos.x > 0 && loginPos.y > 0 &&
	    !(loginPos.x == INACTIVE_POS.x && loginPos.y == INACTIVE_POS.y);
	bool placed = false;
	if (hasRealLoginPos) {
		placed = g_game().internalPlaceCreature(newPlayer, loginPos, false, true);
	}
	if (!placed) {
		if (!g_game().map.getTile(INACTIVE_POS))
			g_game().map.getOrCreateTile(INACTIVE_POS, true);
		placed = g_game().internalPlaceCreature(newPlayer, INACTIVE_POS, false, true);
	}
	if (!placed) {
		auto town = newPlayer->getTown();
		if (town) placed = g_game().internalPlaceCreature(newPlayer, town->getTemplePosition(), false, true);
	}
	if (!placed) {
		botlog::warn("[BotEngine] materializePlayerFromDb: could not place '{}' in world", bot.name);
		return nullptr;
	}
	g_game().addCreatureCheck(newPlayer);
	newPlayer->registerCreatureEvent("BotDeath");
	bot.playerRef = newPlayer;
	s_botSavedFp[bot.guid] = botSaveFingerprint(newPlayer); // #423: just read from the DB
	return newPlayer;
}

// ---- Debug isolation (#124) — see the member comment in bot_engine_impl.hpp ----

// Isolation is only meaningful while something is pinned (#124 review). With an empty pin set it
// would refuse every bot and the sweep would empty the server, so both treat it as OFF.
bool BotEngine::debugIsolateRefuses(uint32_t guid, const char* path) {
	if (!debugIsolate_ || s_debugPinned.empty() || s_debugPinned.count(guid) > 0) {
		return false;
	}
	debugIsolateRefused_++;
	const int64_t now = OTSYS_TIME();
	auto& last = debugIsolateRefuseLogMs_[guid];
	if (last == 0 || now - last >= 60000) {
		last = now;
		std::string name = std::to_string(guid);
		if (auto it = guidToIndex_.find(guid); it != guidToIndex_.end()) {
			name = bots_[it->second].name;
		}
		botlog::debug("[DEBUG_ISOLATE] refused {} for non-pinned bot '{}' (guid={})", path, name, guid);
	}
	return true;
}

std::string BotEngine::debugIsolateTurnOff(const char* why) {
	debugIsolate_ = false;
	debugIsolateRefuseLogMs_.clear();
	// Give back exactly what `debugisolate on` took (#124 review 2): if the scheduler was running
	// when isolation began, restart it; if something else had already stopped it (the debug reload
	// does `schedule off` first), leave it off and say so.
	std::string sched;
	if (debugIsolateStoppedScheduler_) {
		schedulerEnabled_ = true;
		sched = "scheduler restored ON";
	} else {
		sched = schedulerEnabled_ ? "scheduler ON" : "scheduler still OFF (stopped before isolation; `schedule on` to resume)";
	}
	debugIsolateStoppedScheduler_ = false;
	std::string msg = fmt::format("[DEBUG_ISOLATE] OFF ({}): {}", why, sched);
	botlog::warn("{}", msg);
	return msg;
}

void BotEngine::debugIsolateAfterUnpin(uint32_t guid, const char* why) {
	if (!debugIsolate_) {
		return;
	}
	if (s_debugPinned.empty()) {
		debugIsolateTurnOff(fmt::format("the last pinned bot was unpinned via {} -- isolation without a "
			"pinned bot would despawn everything", why).c_str());
		return;
	}
	if (guid != 0) {
		std::string name = std::to_string(guid);
		if (auto it = guidToIndex_.find(guid); it != guidToIndex_.end()) {
			name = bots_[it->second].name;
		}
		botlog::debug("[DEBUG_ISOLATE] '{}' unpinned via {} while isolation is ON: the sweep will "
			"despawn it within 1 s ({} bot(s) still pinned)", name, why, s_debugPinned.size());
	}
}

uint32_t BotEngine::debugIsolateSweep(const char* why) {
	if (!debugIsolate_ || s_debugPinned.empty()) {
		return 0; // never sweep with nothing pinned: that would empty the server
	}
	// Collect first: forceDeactivateBot mutates per-bot maps and may dissolve party hunts.
	std::vector<std::pair<uint32_t, std::string>> victims;
	for (const auto& b : bots_) {
		if (b.guid == 0 || s_debugPinned.count(b.guid) > 0) {
			continue;
		}
		const bool inPool = hibernationPool_.count(b.guid) > 0;
		const auto p = b.getPlayer();
		const bool inWorld = p && !p->isRemoved();
		if (b.active || b.hibernated || inPool || inWorld) {
			victims.emplace_back(b.guid, fmt::format("{}(state={} hib={} world={})", b.name,
				static_cast<int>(b.state), b.hibernated ? 1 : 0, inWorld ? 1 : 0));
		}
	}
	for (const auto& [guid, desc] : victims) {
		forceDeactivateBot(guid);
		botlog::debug("[DEBUG_ISOLATE] despawned non-pinned bot {} guid={} ({})", desc, guid, why);
	}
	debugIsolateDespawned_ += static_cast<uint32_t>(victims.size());
	return static_cast<uint32_t>(victims.size());
}

bool BotEngine::activateBot(uint32_t guid) {
	if (debugIsolateRefuses(guid, "activate")) {
		return false;
	}
	// BOT_CSV: a failed authored-data load poisons the engine — no bot may activate on
	// empty or partial data. ERROR on the first refusal and every ~60s, so the journal
	// says WHY the world is empty; the server itself stays up and keeps serving logins
	// while an admin fixes the file and runs /cavebot reload (success clears the poison).
	// Guarding here covers the population scheduler, which funnels through activateBot.
	if (dataPoisoned_) {
		const int64_t now = OTSYS_TIME();
		if (lastPoisonLogMs_ == 0 || now - lastPoisonLogMs_ >= 60000) {
			lastPoisonLogMs_ = now;
			botlog::error("[BOT_CSV] REFUSING bot {}: authored data failed to load ({})",
				"activation", dataPoisonReason_);
		}
		return false;
	}
	auto it = guidToIndex_.find(guid);
	if (it == guidToIndex_.end()) return false;

	auto& bot = bots_[it->second];
	if (bot.active) return false;
	// Found: a logged-out bot could still carry the hibernated flag (a stray Lua hysteresis
	// hibernate after the logout, see hibernateBot). Logged in with it, the engine ran the bot as
	// hibernated while its body stood frozen in the world, and its next logout left that body behind
	// (deactivateBot removes no body for a hibernated bot). A login is never hibernated.
	if (bot.hibernated) {
		const bool pooled = hibernationPool_.erase(guid) > 0;
		setBotHibernated(bot, false);
		botlog::debug("[BOT_POP] activate-cleared-hibernated bot='{}' guid={} pooled={}", bot.name, guid, pooled ? 1 : 0);
	}
	if (bot.resident) {
		return activateResident(bot);
	}

	// If bot was truly removed from world (true-offline deactivation), reload it from DB.
	// Also re-materialize if the Player still exists but is flagged removed — this catches
	// the death-loop bug (2026-05-22 Leander Frostborn / Keira Mistwalker investigation):
	// bot dies mid-hunt, Player::despawn() (or another path) sets removed=true but doesn't
	// clear bot.playerRef. Without this isRemoved() guard, activateBot reuses the dead
	// Player, processBot's isRemoved check fires next tick, bot deactivates, scheduler
	// re-activates with the same dead Player, loops at 1Hz until restart.
	auto player = bot.getPlayer();
	if (!player || player->isRemoved()) {
		player = materializePlayerFromDb(bot);
		if (!player) return false;
	}

	bot.active = true;
	bot.state = BotAIState::IDLE;
	bot.tickCounter = botInitialTickPhase(bot.guid);  // guid-phased (Phase 1) — not 0
	syncBotLevel(bot, *player, "activate"); // refresh for v2 virtual reroll (#346: logs a change)
	// Share of bots eligible for quest scripts. Deterministic per guid so a bot keeps its
	// role across reconnects. Was hardcoded (guid % 20 == 0); the %100 form is what makes an
	// arbitrary percentage expressible, and at the default 5 it selects a same-sized but
	// different subset — quest-bot identity is recomputed here and persisted nowhere.
	{
		const int32_t questPct = std::clamp(
			static_cast<int32_t>(g_configManager().getNumber(BOT_QUEST_BOT_PCT)), 0, 100);
		bot.isQuestBot = (static_cast<int32_t>(bot.guid % 100) < questPct);
	}

	// Set town from player's DB assignment
	auto town = player->getTown();
	if (town) {
		bot.townId = town->getID();
		auto nameIt = travelTownNames_.find(town->getID());
		bot.townName = (nameIt != travelTownNames_.end()) ? nameIt->second : town->getName();
	}

	// BOT_LIVENESS_PACK Phase C.1: per-bot mount roll (botMountChancePct, default 60),
	// drawing from the bot's owned mount set — the full 235-mount catalog seeded by
	// tools/bot_population_generator/generate.py. The roll and the retry that makes it
	// stick live in rollMountForReconnect (bot_liveness.cpp); this is a true-offline
	// reconnect, so deactivateBot has already dropped the previous roll and it re-rolls
	// unconditionally.
	rollMountForReconnect(bot, player);

	// Bot stays at its current/loaded position (loginPosition from DB).
	// No random teleport — bot continues from wherever it was.
	bot.currentPos = player->getPosition();
	bot.lastPos = bot.currentPos;

	// Correct townId if the DB position drifted away from the player's home town
	// (e.g. virtual sim moved the bot across cities while hibernated, server restart).
	syncTownIdToPos(bot);

	// Saved AI state (e.g. the bot was deactivated mid-hunt by the scheduler); restored further down.
	// Rows older than 24 h (BOT_PERSIST_FRESH_SQL) are ignored (#47 review): since #47 rows of bots
	// outside the startup population survive boot, and a task saved days ago must not resume.
	auto& db = Database::getInstance();
	auto stateResult = db.storeQuery(fmt::format(
		"SELECT `ai_state`, `hunt_script_id`, `hunt_phase`, `waypoint_idx`, `kill_count`, "
		"`travel_dest_town_id`{} FROM `bot_state_persistence` WHERE `guid`={} AND {}",
		advTripColumn() ? ", `adv_trip`" : "", guid, BOT_PERSIST_FRESH_SQL));

	// #283: a bot that was on an Adventurer's Stone trip goes on with it where it stands.
	// #253: one that logs in on the island without a saved trip has lost it. findNearestTown
	// deliberately reads the island as "no town" so a trip keeps its start town -- which left this orphan IDLE on the island with its DB home town (Dink Stirling:
	// town=Carlin, standing off Thais). Take it out the way the forcefield would: to its home temple.
	if (stateResult && !bot.advStoneActive && advTripColumn()) {
		advTripResume(bot, player, stateResult->getString("adv_trip")); // logs [ADVSTONE] restart resume|drop
	}
	if (isOnAdvStoneIsland(bot.currentPos) && !bot.advStoneActive) {
		advTripsOrphaned_++;
		bot.advStoneStartTownId = town ? town->getID() : bot.townId;
		endAdventurerStoneTripAtHome(bot, player, "restart_orphan");
	}

	// Fresh safeTeleportLanding rewind allowance for this activation.
	resetTpRewindBudget(bot.guid);

	// Reset HP and mana
	player->health = player->healthMax;
	player->mana = player->getMaxMana();
	g_game().addCreatureHealth(player);
	g_game().addPlayerMana(player);

	// Equip gear for level and vocation: the backpack is wiped and re-seeded by design (#426: a bot's
	// inventory is seeded and temporary, never persisted). #423: the save baseline follows the seeding.
	equipBotKeepingSaveBase(bot, /*preserveBackpack=*/false);

	// Clear all state (including depot reroll timer + walk target)
	s_depotLockerRerollTime.erase(bot.guid);
	s_depotDwellWalkTarget.erase(bot.guid);
	s_depotDwellWalkFails.erase(bot.guid);
	bot.deathPauseUntil = 0;
	bot.hasWalkTarget = false;
	bot.pendingNavDest.clear();
	bot.walkTarget = Position();
	bot.currentPOI = nullptr;
	bot.pathFailCount = 0;
	bot.consecutivePOIFails = 0;
	bot.visitedPOIs.clear();
	bot.dwellUntil = 0;
	bot.hasDepotTarget = false;
	bot.returningHome = false;
	bot.lastChatTick = 0;
	bot.lastLogTick = 0;

	// Clear combat state
	bot.attackerId = 0;
	bot.pkTarget = 0;
	bot.combatDecision.clear();
	bot.combatStartTime = 0;
	bot.lastCombatProgress = 0;
	bot.lastAttackTime = 0;
	bot.lastHealTime = 0;
	bot.pvpManaSpent = 0;
	bot.ignoredAttackerId = 0;
	bot.ignoredHitBack = false;
	bot.defenseScanCooldown = 0;
	bot.hasPCPos = false;
	bot.seenPKers.clear();

	// Clear hunt state
	bot.huntScriptId = 0;
	bot.huntKillCount = 0;
	bot.huntTargetId = 0;
	bot.huntCooldownUntil = 0;
	bot.huntIgnoredMonsters.clear();
	bot.huntDebugKillLimit = 0;

	// Clear travel state
	bot.travelDestTownId = 0;
	bot.travelPhase.clear();
	bot.pendingHuntAfterTravel = false;
	bot.travelDestVerified = false;
	bot.triedRouteSources.clear();
	bot.lastRouteDestination.clear();

	// Clear city route state
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;

	// Clear floor change state
	resetFloorChange(bot);

	// Start with logging off — auto-enabled when cast viewers join
	bot.verboseLog = false;
	bot.verboseLogManual = false;

	player->setFightMode(FIGHTMODE_ATTACK);

	// Enable cast broadcasting so @cast viewers can watch this bot.
	enableBotCastBroadcast(guid, player);
	botGuildOnlineSync(player, "activate"); // #435

	// Initialize reroll timer (short delay before first autonomous activity)
	bot.nextRerollTime = OTSYS_TIME() + uniform_random(5, 15) * 1000;
	bot.postActivationReroll = true;

	// #27: logged out in a bed last time (deactivated or restarted while asleep): get up from it.
	finishBedWake(bot, player, "activate");
	bedDecision_.erase(guid); // a fresh login rolls its bed logout afresh

	// Restore the saved AI state read above.
	if (stateResult) {
		restoreSingleBotState(bot, stateResult);
		g_botDatabaseTasks().execute(fmt::format("DELETE FROM `bot_state_persistence` WHERE `guid`={}", guid));
		persistRowAppliedByActivate_.insert(guid); // #364 A: restoreAllStates must not apply it again
		bot.activatedAt = 0; // already has a task — no 1-min fallback needed
		botlog::debug("[BotEngine] Activated bot '{}' (guid={}, town={}, pos=({},{},{}) — state restored)",
			player->getName(), guid, bot.townId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	} else if (bootWarmStart(bot, player)) {
		// #482: started mid-hunt / mid-dwell like a restored bot -- no 1-min fallback (it would
		// teleport a bot with no walk target back to its temple).
		bot.activatedAt = 0;
		botlog::debug("[BotEngine] Activated bot '{}' (guid={}, town={}, pos=({},{},{}) — boot warm start)",
			player->getName(), guid, bot.townId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	} else {
		// No saved state — start 1-min fallback timer in case bot is in a bad position
		bot.activatedAt = OTSYS_TIME();
		botlog::debug("[BotEngine] Activated bot '{}' (guid={}, town={}, pos=({},{},{}))",
			player->getName(), guid, bot.townId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	}
	// #492: more bots are inside houses now (virtual visits), so more of them are saved/logged out
	// there. A bot that comes back inside a house without a run walks out through the scoped
	// planner (door handling) on its first POI walk, as endHouseVisit would have arranged.
	if (!isHouseVisiting(guid) && bedSleepers_.count(guid) == 0) {
		if (const auto& t = g_game().map.getTile(player->getPosition()); t && t->getHouse()) {
			s_houseExitPlanner.insert(guid);
			// ...unless no walk out starts there, or no bot owns the house: it leaves at once.
			houseExitGuard(bot, "activate", true);
		}
	}
	return true;
}

// #482 boot warm start. At a fresh boot a bot with no saved task logs in on its DB row's tile: for a
// new database (and for every idle bot of a crashed server) that is mostly a temple or a depot, so the
// population leaves the same few tiles together and a player who logs in early sees a crowd marching
// out of the temple. Within the boot window (botBootWarmStartWindowSec after the process started; an
// activation later on, a scheduler re-activation or a party conscription, never qualifies) a
// botBootWarmStartPct share of those bots starts mid-activity instead:
//   hunt  (botBootWarmStartHuntPct): the hunt virtualTryStartHunt would pick for it (same filters:
//         level, vocation mask, hurtable targets, reservations, danger, death avoidance), entered at
//         a random patrol node (botPatrolEntryIdx, the route-desync roll), with part of its hunt clock
//         already spent. A hunt in another town is entered directly (warmStart skips the boat).
//   house (#492, BOOT_WARM_HOUSE_PCT of the rest): part-way through a visit to a bot-owned house of
//         its town (bootWarmHouse, bot_house.cpp): asleep in a bed, training on a dummy, idling.
//   town  (the rest): dwelling 1-2 tiles from a random static town POI of its town (depot, shop,
//         NPC, dock; never the temple or the Adventurer's Stone), with part of the dwell spent.
// The move is the activation's own: rescueTeleport (no watcher can exist at boot, and a watched end
// would be staged off-screen anyway). Returns false = nothing changed, the bot starts as before.
bool BotEngine::bootWarmStart(BotState& bot, const std::shared_ptr<Player>& player) {
	static uint32_t s_warmHunt = 0, s_warmTown = 0, s_warmHouse = 0, s_warmMiss = 0;
	const int32_t pct = std::clamp(static_cast<int32_t>(g_configManager().getNumber(BOT_BOOT_WARM_PCT)), 0, 100);
	if (pct <= 0 || !player) return false;
	const int64_t windowMs = std::max<int64_t>(0, g_configManager().getNumber(BOT_BOOT_WARM_WINDOW_SEC)) * 1000LL;
	const int64_t uptimeMs = OTSYS_TIME(true) - static_cast<int64_t>(ProtocolStatus::start);
	if (uptimeMs < 0 || uptimeMs > windowMs) return false;
	if (bot.advStoneActive || isOnAdvStoneIsland(bot.currentPos) || s_debugPinned.count(bot.guid) > 0) return false;
	if (!bedSleepers_.empty() && bedSleepers_.count(bot.guid) > 0) return false;
	if (bot.partyHuntId != 0 || bot.state != BotAIState::IDLE) return false;
	// #29 (crystal): a bot whose DB tile is stranded (more than STRANDED_TEMPLE_DIST from every serviceable
	// temple, not in a house) always takes the warm start. Before, the share that lost the roll went IDLE on
	// that tile and its first reroll walked/teleported/snapped it home: every boot [STRANDED] recover of four
	// 500-bot keepawake runs (28-39 per boot, all in the first 2 minutes) was such a bot.
	const bool strandedStart = isStrandedStart(bot.currentPos);
	if (!strandedStart && uniform_random(1, 100) > pct) return false;

	const Position from = bot.currentPos;
	const int64_t now = OTSYS_TIME();
	const bool wantHunt = uniform_random(1, 100) <= std::clamp(static_cast<int32_t>(g_configManager().getNumber(BOT_BOOT_WARM_HUNT_PCT)), 0, 100);

	if (wantHunt && virtualTryStartHunt(bot, /*warmStart=*/true)) {
		const HuntScript* script = nullptr;
		for (const auto& s : huntScripts_) {
			if (s.id == bot.huntScriptId) { script = &s; break; }
		}
		if (script && !script->patrolWaypoints.empty() && bot.state == BotAIState::HUNTING) {
			size_t entryIdx = botPatrolEntryIdx(script->patrolWaypoints, *script);
			if (entryIdx >= script->patrolWaypoints.size()) entryIdx = 0;
			const Position landing = safeTeleportLanding(bot, script->patrolWaypoints[entryIdx].pos,
				&script->patrolWaypoints, &entryIdx, "bootWarm");
			if (landing.x != 0 && BOT_RESCUE_TELEPORT(bot, player, landing, true) == RETURNVALUE_NOERROR) {
				bot.currentPos = landing;
				bot.lastPos = landing;
				syncTownIdToPos(bot);
				// Part of the hunt is already behind it: 10-70 % of the clock virtualTryStartHunt set,
				// keeping at least 2 minutes ahead.
				const int64_t total = std::max<int64_t>(bot.huntEndTime - bot.huntStartTime, 120000);
				const int64_t spent = total * uniform_random(10, 70) / 100;
				bot.huntStartTime = now - spent;
				bot.huntEndTime = std::max<int64_t>(now + 120000, bot.huntStartTime + total);
				beginHuntPhase(bot, HuntPhase::PATROLLING, entryIdx);
				if (bot.state == BotAIState::HUNTING && bot.huntPhase == HuntPhase::PATROLLING) {
					s_warmHunt++;
					botlog::debug("[BOOT_WARM] bot='{}' guid={} kind=hunt script={} '{}' wp={}/{} from=({},{},{}) to=({},{},{}) "
						"town={} far={} totals hunt={} town={} house={} miss={}", bot.name, bot.guid, script->id, script->name, entryIdx + 1,
						script->patrolWaypoints.size(), from.x, from.y, from.z, landing.x, landing.y, landing.z, bot.townId,
						strandedStart ? 1 : 0, s_warmHunt, s_warmTown, s_warmHouse, s_warmMiss);
					return true;
				}
			}
		}
		// Could not place it: hand the reservation back the way a dropped restore does (the bot has not
		// moved, so none of abortHunt's way-home logic applies), and try a town spot instead.
		if (bot.huntScriptId != 0) {
			if (auto r = activeHunts_.find(bot.huntScriptId); r != activeHunts_.end() && r->second == bot.guid) {
				activeHunts_.erase(r);
			}
			if (script && !script->spawnGroup.empty()) {
				if (auto g = activeSpawnGroups_.find(script->spawnGroup); g != activeSpawnGroups_.end() && g->second == bot.guid) {
					activeSpawnGroups_.erase(g);
				}
			}
		}
		bot.huntScriptId = 0;
		bot.huntTownId = 0;
		bot.huntPhase = HuntPhase::PREPARING;
		bot.huntWaypointIdx = 0;
		bot.prepareWaitUntil = 0;
		bot.state = BotAIState::IDLE;
	}

	// #492 house: of the non-hunt share, BOOT_WARM_HOUSE_PCT start part-way through a visit to a
	// bot-owned house of their town (asleep in a bed, training on a dummy, idling), when house visits
	// are on (botHouseVisitPct > 0). A constant, not a key: it splits the existing non-hunt share
	// and keeps this a .so-only change. A miss falls through to the town spot.
	static constexpr int32_t BOOT_WARM_HOUSE_PCT = 40;
	if (!wantHunt && uniform_random(1, 100) <= BOOT_WARM_HOUSE_PCT && bootWarmHouse(bot, player)) {
		s_warmHouse++;
		botlog::debug("[BOOT_WARM] bot='{}' guid={} kind=house from=({},{},{}) to=({},{},{}) town={} far={} "
			"totals hunt={} town={} house={} miss={}", bot.name, bot.guid, from.x, from.y, from.z, bot.currentPos.x,
			bot.currentPos.y, bot.currentPos.z, bot.townId, strandedStart ? 1 : 0, s_warmHunt, s_warmTown, s_warmHouse, s_warmMiss);
		return true;
	}

	// Town spot: a random static POI of the bot's town that is not the temple or the stone.
	const auto& allPOIs = getCityPOIs();
	const auto it = allPOIs.find(bot.townId);
	if (it != allPOIs.end() && !it->second.empty()) {
		std::vector<const BotPOI*> cands;
		for (const auto& poi : it->second) {
			if (poi.type != POIType::DEPOT && poi.type != POIType::SHOP && poi.type != POIType::NPC && poi.type != POIType::BOAT) continue;
			if (levelGateRefuses(bot, poi.pos, "bootWarm", false)) continue;
			cands.push_back(&poi);
		}
		for (int tries = 0; tries < 4 && !cands.empty(); tries++) {
			const size_t pick = static_cast<size_t>(uniform_random(0, static_cast<int32_t>(cands.size()) - 1));
			const BotPOI* poi = cands[pick];
			const Position landing = findRandomTileNear(poi->pos, 2);
			if (landing.x == 0 || BOT_RESCUE_TELEPORT(bot, player, landing, false) != RETURNVALUE_NOERROR) {
				cands.erase(cands.begin() + static_cast<std::ptrdiff_t>(pick));
				continue;
			}
			bot.currentPos = landing;
			bot.lastPos = landing;
			bot.currentPOI = poi;
			bot.visitedPOIs.insert(poi->name);
			const bool shortDwell = poi->type == POIType::NPC || poi->type == POIType::SHOP;
			const int32_t dwellSec = shortDwell
				? uniform_random(g_configManager().getNumber(BOT_DWELL_NPC_MIN_SEC), g_configManager().getNumber(BOT_DWELL_NPC_MAX_SEC))
				: uniform_random(g_configManager().getNumber(BOT_DWELL_POI_MIN_SEC), g_configManager().getNumber(BOT_DWELL_POI_MAX_SEC));
			// Mid-dwell: 20-100 % of it still ahead.
			bot.dwellUntil = now + static_cast<int64_t>(dwellSec) * 1000LL * uniform_random(20, 100) / 100;
			bot.state = BotAIState::DWELLING;
			s_warmTown++;
			botlog::debug("[BOOT_WARM] bot='{}' guid={} kind=town poi='{}' from=({},{},{}) to=({},{},{}) town={} far={} "
				"totals hunt={} town={} house={} miss={}", bot.name, bot.guid, poi->name, from.x, from.y, from.z, landing.x, landing.y,
				landing.z, bot.townId, strandedStart ? 1 : 0, s_warmHunt, s_warmTown, s_warmHouse, s_warmMiss);
			return true;
		}
	}
	s_warmMiss++;
	botlog::debug("[BOOT_WARM] bot='{}' guid={} kind=none (wanted {}) at=({},{},{}) far={} totals hunt={} town={} house={} miss={}",
		bot.name, bot.guid, wantHunt ? "hunt" : "town", bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, strandedStart ? 1 : 0, s_warmHunt,
		s_warmTown, s_warmHouse, s_warmMiss);
	if (strandedStart) {
		// #29: the bot stays on a stranded tile and its first reroll logs a [STRANDED] recover. Expected 0 per boot.
		botlog::debug("[BOOT_WARM] stranded-miss bot='{}' guid={} town={} at=({},{},{}) -> first reroll recovers it", bot.name,
			bot.guid, bot.townId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	}
	return false;
}

bool BotEngine::enableBotCastBroadcast(uint32_t guid, const std::shared_ptr<Player>& player) {
	if (!player) {
		return false;
	}
	const bool wasBroadcasting = player->isCastBroadcasting();
	// In-memory flag first: botCameraLogin reads only this. The cast_broadcasters INSERT goes
	// async via DatabaseTasks so a reload or wake burst (hundreds in succession) does not stall
	// the dispatcher on serial DB writes. ON DUPLICATE KEY makes a re-assert harmless.
	player->setCastBroadcasting(true);
	auto& db = Database::getInstance();
	g_botDatabaseTasks().execute(fmt::format(
		"INSERT INTO `cast_broadcasters` (`player_id`, `player_name`) VALUES ({}, {}) "
		"ON DUPLICATE KEY UPDATE `player_name` = {}",
		guid, db.escapeString(player->getName()), db.escapeString(player->getName())));
	return wasBroadcasting;
}

bool BotEngine::deactivateBot(uint32_t guid) {
	auto it = guidToIndex_.find(guid);
	if (it == guidToIndex_.end()) return false;

	auto& bot = bots_[it->second];
	if (!bot.active) return false;
	if (bot.state != BotAIState::IDLE && bot.state != BotAIState::DWELLING) return false;
	if (assistHoldsBot(guid, "deactivate")) return false; // #80 round 13: an assist ally is not logged out
	if (isRaidMember(guid)) return false; // Nor a member of a boss raid
	audClearFirstActPending(guid); // #125 review

	// BOT_PARTY_LEAK_FIX: last exit before the Player handle goes. deactivateBot had NO party
	// handling at all, so a bot carrying a stale Canary party (engine state already zero, so the
	// partyHuntId-keyed cleanups elsewhere skip it) took the party into oblivion with it — and if
	// it was the Canary leader, the members were left holding a party nothing can ever disband.
	reclaimStaleCanaryParty(guid, "deactivateBot");
	// #102: a deactivated sleeper keeps its bed (a player who logged out in bed); activation's
	// finishBedWake gets it up next time. A pending rescue simply ends.
	dropPendingRescue(guid, "deactivate");
	bedSleepers_.erase(guid);
	bedLogouts_.erase(guid);  // a pending bed logout ends with the bot (completeLiveBedLogout read it first)
	bedDecision_.erase(guid);
	endIceFishSession(bot, "deactivated");
	clearLootState(bot.guid);

	// BOT_PARTY_INVITE_RENDEZVOUS §3.9b: same invitation hole as hibernateBot — reclaim handles
	// party MEMBERSHIP, not pending invitations, and the removeCreature below is also
	// isLogout=false. Without this the shared_ptr in the inviter's inviteList outlives
	// removePlayer entirely.
	if (auto invPlayer = bot.getPlayer()) {
		invPlayer->clearPartyInvitations();
	}
	if (s_pendingInvites.erase(guid) > 0) {
		s_prv.staleCleared++;
		botlog::debug("[BotEngine] [PINVITE] stale-cleared: bot='{}' site=deactivateBot", bot.name);
	}
	s_inviteDebugKeepAlive.erase(guid);
	endSpar(guid, "deactivate"); // #87

	auto& db = Database::getInstance();

	if (bot.pendingWalkPauseEventId != 0) {
		g_dispatcher().stopEvent(bot.pendingWalkPauseEventId);
		bot.pendingWalkPauseEventId = 0;
	}

	// A hibernated bot is already out of the world: its Player lives only in
	// hibernationPool_ and its real position is the virtual sim's currentPos (#60).
	const bool wasHibernated = bot.hibernated;
	auto player = bot.getPlayer();
	if (!player && wasHibernated) {
		if (auto pooled = hibernationPool_.find(guid); pooled != hibernationPool_.end()) {
			player = pooled->second;
		}
	}
	if (player) {
		// Save current position to players table before removing from world
		auto pos = wasHibernated ? bot.currentPos : player->getPosition();
		// Never persist an unset position: a hibernated bot whose virtual sim never stamped
		// currentPos would be written to (0,0,z) and log in off-map next time.
		if (pos.x > 0) {
			// #284: a Player save still queued on the save pool (the hibernation's, or the one
			// removeCreature below schedules) writes loginPosition AFTER this UPDATE; let it agree.
			player->loginPosition = pos;
			g_botDatabaseTasks().execute(fmt::format(
				"UPDATE `players` SET `posx`={}, `posy`={}, `posz`={} WHERE `id`={}{}",
				pos.x, pos.y, pos.z, guid, botcompat::worldFilter()));
		}

		// #423: activateBot re-loads a deactivated bot from the DB (materializePlayerFromDb), and nothing
		// saved this Player on the way out (removeCreature below is isLogout=false, the pool entry is just
		// dropped). See saveBotPlayerOnLeave.
		saveBotPlayerOnLeave(bot, player, wasHibernated, "deactivate");

		// True offline: remove bot from game world (like a player disconnect)
		player->setCastBroadcasting(false);
		// JITTER FIX: async DELETE — sync executeQuery on dispatcher caused multi-second
		// stalls when MySQL was slow (Sonnet-diagnosed Finding 1 root cause). The
		// in-memory setCastBroadcasting(false) already disconnects viewers; DB cleanup
		// is non-critical and can be async.
		g_botDatabaseTasks().execute(fmt::format("DELETE FROM `cast_broadcasters` WHERE `player_id` = {}", guid));
		// Found: a bot flagged hibernated whose Player is still in the world (a stray flag, see
		// activateBot) is a body: it leaves the world like an awake one, never stays behind.
		const bool bodyInWorld = !wasHibernated || !player->isRemoved();
		if (wasHibernated && bodyInWorld) {
			botlog::debug("[BOT_POP] ghost-body removed bot='{}' guid={} at=({},{},{})", bot.name, guid,
				player->getPosition().x, player->getPosition().y, player->getPosition().z);
		}
		if (bodyInWorld) {
			// #275: a logout in front of someone. The population scheduler skips on-screen bots
			// while the guard is on; reclaim-to-inactive arrives here only through hibernateBot's gate.
			if (!currentAnchorPts_.empty()) {
				const InViewHit seen = inViewOf(pos, 0);
				if (seen.any) {
					s_inView60s.vanish++;
					botlog::debug("[INVIEW] hibernate vanish path=deactivate guard={} bot='{}' at=({},{},{}) anchor=({},{},{})",
						s_inViewGuardOn ? "on" : "off", bot.name, pos.x, pos.y, pos.z, seen.who.x, seen.who.y, seen.who.z);
				}
			}
			s_inViewWalkIn.erase(guid);
			g_game().removeCreature(player, false);
			g_game().removePlayer(player);
		}
		player->setOnline(false);
		botGuildOnlineSync(player, "deactivate"); // #435: the list must not keep the released Player alive
		bot.playerRef = std::weak_ptr<Player>(); // release reference
	}
	if (wasHibernated) {
		// Deactivated means truly offline, not "asleep": drop the pooled Player (saved above when
		// anything changed, #423) so activateBot re-materializes it from the DB, and leave the
		// hibernation bookkeeping so it is no longer listed or woken as a hibernated bot.
		hibernationPool_.erase(guid);
		if (player) {
			g_game().setPlayerAway(player, false); // now VIP lists see it log out
		}
		setBotHibernated(bot, false);
	}

	// Cleanup stuck-loop counters
	s_fcConsecutiveFailures.erase(guid);
	s_lastRouteSource.erase(guid);
	s_lastHeartbeat.erase(guid);
	s_depotLockerRerollTime.erase(guid);
	s_depotDwellWalkTarget.erase(guid);
	s_depotDwellWalkFails.erase(guid);
	s_lastFcPositions.erase(guid);
	s_leavingPhaseStart.erase(guid);
	s_leavingWpTimer.erase(guid);
	s_leavingCombat.erase(guid); // #413
	s_huntTravelStart.erase(guid);
	s_walkTargetTimer.erase(guid);
	s_roam.erase(guid);        // BOT_AMBIENT_ROAM: session + its reserve slot
	s_roamLedger.erase(guid);
	clearPlannerWalk(guid);
	clearFishingRun(guid);
	clearIdleDefense(bot, "deactivate"); // #171
	dropIdleDefense(guid);
	endHouseVisit(guid, "unregister");
	endShrineVisit(guid, "unregister");
	dropEventRun(guid, "unregister");
	clearShrineBlacklist(guid);
	s_travelFcRecoveryCount.erase(guid);
	s_travelStartTime.erase(guid);
	s_travelDestPOI.erase(guid);
	s_travelArriveTarget.erase(guid);
	s_travelSrcPOI.erase(guid);
	s_travelTalkStep.erase(guid);
	s_fightJourney.erase(guid);  // #301
	s_journeyPzHold.erase(guid); // #301
	s_roshTrip.erase(guid); // #291 (s_roshArriveMode is kept: it is where the bot is, not what it does)
	s_routeResumeAfterWake.erase(guid);
	s_lastRouteEndPos.erase(guid);
	walkPauseInfo_.erase(guid);
	s_walkObsPending.erase(guid); // #120
	clearWalkDesync(guid);        // #144
	botMoveForget(guid);          // #198
	s_walkObsNextCheckMs.erase(guid);
	// Dropping the mount roll here is what makes a true-offline deactivate→activate cycle a
	// genuine reconnect: activateBot then finds no entry and re-rolls unthrottled.
	botMountWants_.erase(guid);
	clearDepotBlacklist(guid);
	s_tpRewindBudget.erase(guid);

	bot.active = false;
	bot.state = BotAIState::INACTIVE;
	bot.activatedAt = 0;
	botlog::debug("[BotEngine] Deactivated bot '{}' — removed from world", bot.name);
	return true;
}

// ============================================================================
// Hibernation: full despawn while preserving AI state
// ============================================================================
//
// Differs from deactivateBot in two key ways:
//   1. BotState is NOT cleared — huntScriptId, huntPhase, partyHuntId, fcState, etc.
//      survive across hibernate/wake so the AI resumes seamlessly.
//   2. Static maps (s_lastHeartbeat, s_*RouteState, etc.) are NOT erased — they're
//      part of the AI's working memory.
//
// Wake re-creates the Player from DB via materializePlayerFromDb() WITHOUT calling
// activateBot (which would reset hunt state via lines ~1944-1998 in this file).

// #115 density-gate backoff: guid -> earliest time the gate may be asked again. Written and read
// only by wakeBot in this TU, so a TU-local is right; dlclose wipes it.
namespace {
	constexpr int64_t DENSITY_BACKOFF_MS = 5000;
	std::unordered_map<uint32_t, int64_t> s_densityBackoff;

	// #386: `[error] [<npc> NpcHandler:say] - Player parameter for npc '<npc>' is missing, nil or not found`.
	// NpcHandler:say (npclib) answers a player 1 s later through addEvent(SayEvent, ..., playerId), and
	// removeInteraction does not stop that event; SayEvent then looks the player up by id. A bot hibernated
	// in that second is gone from the game (removeCreature), so the reply finds no player and logs the error
	// (boat captains: hi / destination / yes, each answered 1 s later). The guard is ours, not the NPC
	// script's: an ambient hibernate of a bot that an NPC within talk range (4, same floor) is interacting
	// with is deferred up to NPC_TALK_HIB_DEFER_MS from the first refusal of the streak -- longer than the
	// NPC's 1 s reply delay -- and then let through (an NPC keeps its focus until the bot walks away or the
	// dialogue times out; hibernation must not wait for that). Explicit paths (admin, bed, hibernateall) and
	// the party cascade are not deferred. Telemetry `[NPC_TALK] hibernate deferred|released|defer-expired`.
	// #410: round 7 saw 55 of 81 defers expire on the fixed 3 s (68 %): an NPC keeps its focus long after
	// its reply (boat captains until the bot walks off or the dialogue times out), so "still interacting"
	// never ends in time. The defer now ends once the reply is out: NPC_TALK_REPLY_WINDOW_MS after the
	// bot's own last say (s_botLastSayMs: the SayEvent is 1 s, a message table at most ~1 s more) and at
	// least NPC_TALK_MIN_DEFER_MS after the first refusal (covers a say the engine did not make, e.g. the
	// Lua layer's). The cap now only bounds a bot that keeps talking.
	constexpr int64_t NPC_TALK_HIB_DEFER_MS = 6000;
	constexpr int64_t NPC_TALK_REPLY_WINDOW_MS = 2000;
	constexpr int64_t NPC_TALK_MIN_DEFER_MS = 1200;
	constexpr int64_t NPC_TALK_HIB_STREAK_GAP_MS = 1500;     // no ask for this long = the next ask starts a new streak
	// #420: a bot that has left its NPC's view (the board fallback of an NPC ride teleports it to the far
	// dock) while that NPC still holds its focus: its reply can come up to ~4 s after the bot's last line
	// (round 9: Kador / Charles said 4.0 s before the error, Lorrin / Captain Bluebear 4.1 s). The away
	// defer holds the hibernate this long after the last NPC-channel line, inside the same 6 s cap.
	constexpr int64_t NPC_TALK_AWAY_REPLY_WINDOW_MS = 5000;
	// #433: round 12, `cleared why=npc_done lastSayAgo=540ms`, then Melian's reply 455 ms later for the gone
	// player. "No NPC interacting" is not "nothing queued": NpcHandler:unGreet says the farewell THEN calls
	// removeInteraction, StdModule.travel removes the interaction, says "Set the sails!" and teleports, and
	// removeInteraction never stops a SayEvent. npclib queues every reply as addEvent(SayEvent,
	// talkDelayTimeForOutgoingMessages * 1000) (npc_handler.lua:668), and talkDelayTimeForOutgoingMessages
	// is 1 s for every NPC (npc_handler.lua:77, no NPC sets it). The NPC hears the line in the same call
	// (Npc::onCreatureSay from internalCreatureSay / botSayToNpc), so the reply fires 1000 ms after the
	// bot's line; message tables (doNPCTalkALot) and walk-away lines go through Npc:sayWithDelay, whose
	// sayFunction does not look the player up. So a bot whose last line is younger than this window and
	// that an NPC may still answer is held (via=queued); +500 ms covers dispatcher lateness.
	constexpr int64_t NPC_TALK_SAYEVENT_MS = 1000;
	constexpr int64_t NPC_TALK_QUEUED_WINDOW_MS = NPC_TALK_SAYEVENT_MS + 500;
	// #429: every entry is an OPEN defer (each streak starts with a `deferred` line) and leaves the map only
	// through endNpcTalkDefer or the released/defer-expired lines, so every defer logs exactly one end.
	struct NpcTalkHibStreak {
		int64_t sinceMs = 0;   // first refusal of the streak
		int64_t lastAskMs = 0; // the Lua hysteresis re-asks every 300 ms while it wants the bot asleep
		int64_t lastAnyAskMs = 0; // #429: last hibernate ask of any kind (an earlier guard may have refused it)
		std::string bot;
		std::string npc;
		uint32_t npcId = 0;       // #433: the NPC that opened the streak (npcReplyQueued looks it up)
		const char* via = "near"; // near | away (#420) | queued (#433)
		bool queuedLogged = false; // #433: the `held ... via=queued` line is logged once per streak
	};
	std::unordered_map<uint32_t, NpcTalkHibStreak> s_npcTalkHibSince;
	uint64_t s_npcTalkHibDeferred = 0, s_npcTalkHibExpired = 0, s_npcTalkHibReleased = 0, s_npcTalkHibCleared = 0;
	uint64_t s_npcTalkHibQueued = 0; // #433: streaks held because a reply was still queued after the focus ended
	int64_t s_npcTalkSweepMs = 0;

	// #429: round 11, 14 of 21 defers never logged an end. A defer ends without reaching the
	// released/defer-expired branch when the next hibernate ask finds the dialogue over (npc_done), when
	// the asks stop (no_ask: the bot stays awake), when they keep coming but an earlier guard refuses them
	// (refused: in view, trade, pin), when an explicit path or the party cascade hibernates the bot past
	// the defer (bypassed:<path>), or when the bot leaves the engine (gone).
	void endNpcTalkDefer(std::unordered_map<uint32_t, NpcTalkHibStreak>::iterator it, int64_t nowMs, std::string_view why) {
		const auto& st = it->second;
		const auto sayIt = s_botLastSayMs.find(it->first);
		const int64_t lastSayMs = sayIt != s_botLastSayMs.end() ? sayIt->second : 0;
		s_npcTalkHibCleared++;
		botlog::debug("[NPC_TALK] hibernate cleared bot='{}' guid={} npc='{}' after={}ms why={} lastAskAgo={}ms lastSayAgo={}ms via={} "
		                "total={} of deferred={} (released={} expired={} open={})",
			st.bot, it->first, st.npc, nowMs - st.sinceMs, why, nowMs - st.lastAskMs, lastSayMs > 0 ? nowMs - lastSayMs : -1,
			st.via, s_npcTalkHibCleared, s_npcTalkHibDeferred, s_npcTalkHibReleased, s_npcTalkHibExpired,
			s_npcTalkHibSince.size() - 1);
		s_npcTalkHibSince.erase(it);
	}

	std::shared_ptr<Npc> npcTalkingTo(const std::shared_ptr<Player>& player) {
		if (!player) {
			return nullptr;
		}
		const Position at = player->getPosition();
		for (const auto& cr : Spectators().find<Npc>(at, false, 4, 4, 4, 4)) {
			if (!cr || cr->getPosition().z != at.z) {
				continue;
			}
			if (auto npc = cr->getNpc(); npc && npc->isInteractingWithPlayer(player->getID())) {
				return npc;
			}
		}
		return nullptr;
	}

	// #420: the NPC that still holds this bot's dialogue from out of talk range (see s_botNpcDialog).
	std::shared_ptr<Npc> npcTalkingToAway(uint32_t guid, const std::shared_ptr<Player>& player, int64_t nowMs) {
		const auto it = s_botNpcDialog.find(guid);
		if (it == s_botNpcDialog.end() || !player || it->second.focusDropped) {
			return nullptr; // #433: a line that ended the dialogue is npcReplyQueued's (1.5 s, not 5 s)
		}
		if (nowMs - it->second.lastSayMs >= NPC_TALK_AWAY_REPLY_WINDOW_MS) {
			s_botNpcDialog.erase(it);
			return nullptr;
		}
		// Not "still interacting": npclib drops the focus of a player who left its range on its next think,
		// but a SayEvent already queued for that player still fires. The window alone bounds the wait.
		const auto npc = g_game().getNpcByID(it->second.npcId);
		if (!npc || npc->isRemoved()) {
			return nullptr;
		}
		return npc;
	}

	// #433: no NPC holds the bot, but one may still answer it (see NPC_TALK_QUEUED_WINDOW_MS): the NPC of
	// an open defer, the NPC whose focus the bot's last NPC-channel line dropped, or -- for a local line
	// such as a chat "bye" -- any NPC in talk range. Only while the bot's last line is younger than the
	// window, or an open defer is younger than NPC_TALK_MIN_DEFER_MS (a line the engine did not say).
	std::shared_ptr<Npc> npcReplyQueued(uint32_t guid, const std::shared_ptr<Player>& player, int64_t nowMs) {
		const auto sayIt = s_botLastSayMs.find(guid);
		const int64_t lastSayMs = sayIt != s_botLastSayMs.end() ? sayIt->second : 0;
		const bool recentSay = lastSayMs > 0 && nowMs - lastSayMs < NPC_TALK_QUEUED_WINDOW_MS;
		const auto open = s_npcTalkHibSince.find(guid);
		const bool openYoung = open != s_npcTalkHibSince.end() && nowMs - open->second.sinceMs < NPC_TALK_MIN_DEFER_MS;
		if (!recentSay && !openYoung) {
			return nullptr;
		}
		const auto alive = [](uint32_t npcId) -> std::shared_ptr<Npc> {
			const auto npc = npcId != 0 ? g_game().getNpcByID(npcId) : nullptr;
			return npc && !npc->isRemoved() ? npc : nullptr;
		};
		if (open != s_npcTalkHibSince.end()) {
			if (auto npc = alive(open->second.npcId)) {
				return npc;
			}
		}
		if (const auto d = s_botNpcDialog.find(guid); d != s_botNpcDialog.end() && d->second.focusDropped) {
			if (auto npc = alive(d->second.npcId)) {
				return npc;
			}
		}
		if (!recentSay || !player) {
			return nullptr;
		}
		const Position at = player->getPosition();
		for (const auto& cr : Spectators().find<Npc>(at, false, 4, 4, 4, 4)) {
			if (cr && cr->getPosition().z == at.z) {
				if (auto npc = cr->getNpc()) {
					return npc;
				}
			}
		}
		return nullptr;
	}
}

// #276 telemetry: one `[PIN] hibernate skipped` line per pinned bot per minute, with the running
// refusal count (the Lua hysteresis re-asks every 300 ms, so an unthrottled line would flood).
void BotEngine::notePinHibernateSkip(const BotState& bot, std::string_view path) {
	s_pinHibSkipsTotal++;
	auto& rec = s_pinHibSkips[bot.guid];
	rec.count++;
	const int64_t nowMs = OTSYS_TIME();
	if (rec.lastLogMs == 0 || nowMs - rec.lastLogMs >= 60000) {
		rec.lastLogMs = nowMs;
		botlog::debug("[PIN] hibernate skipped bot='{}' guid={} path={} refusals={} total={} "
			"(pinned: no hibernation; `/cavebot <bot> hibernate` still works)",
			bot.name, bot.guid, path, rec.count, s_pinHibSkipsTotal);
	}
}

bool BotEngine::hibernateBot(uint32_t guid) {
	auto it = guidToIndex_.find(guid);
	if (it == guidToIndex_.end()) return false;

	auto &bot = bots_[it->second];
	if (bot.hibernated) return false;
	// Found: a logged-out bot has no body to take off the map. The Lua hysteresis still asked
	// (its cache held the bot as awake), and the flag it left made the next login a frozen body.
	if (!bot.active && !bot.getPlayer()) {
		botlog::debug("[BOT_POP] stray-hibernate refused bot='{}' guid={} (logged out)", bot.name, guid);
		return false;
	}
	// #275 in-view guard: never take a body off a screen someone is looking at. Ahead of every side
	// effect below (flushPendingRescue alone would teleport the bot). Explicit callers tag the path;
	// the leader cascade's member calls were pre-checked at the leader and must not split the party.
	const char* hibPath = s_inPartyHibernateCascade ? "cascade" : (s_hibernatePath ? s_hibernatePath : "lua");
	s_hibernatePath = nullptr;
	if (auto open = s_npcTalkHibSince.find(guid); open != s_npcTalkHibSince.end()) {
		open->second.lastAnyAskMs = OTSYS_TIME(); // #429: an ask an earlier guard refuses still counts as an ask
	}
	const std::string_view hibPathSv(hibPath);
	const bool hibExplicit = hibPathSv == "admin" || hibPathSv == "bed" || hibPathSv == "hibernateall";
	// #109 scale test: `keepawake on` holds every bot awake; only an operator's per-bot or bulk hibernate passes.
	if (s_keepAwakeUntilMs != 0 && !s_inPartyHibernateCascade && hibPathSv != "admin" && hibPathSv != "hibernateall") [[unlikely]] {
		++s_keepAwakeRefused;
		return false;
	}
	// #80 round 13: a guild-assist ally leaves only through its own logout (after the PZ wait, off every
	// screen) or an operator's `/cavebot <bot> hibernate`. Every other path -- the Lua hysteresis, roam,
	// hibernateall, a party cascade -- is held, bounded by the ally's phase caps.
	if (hibPathSv != "admin" && hibPathSv != "guild_assist" && assistHoldsBot(guid, hibPathSv)) return false;
	// A member of a boss raid stays awake from the entrance pad until it is home.
	if (const auto raidIt = guidToIndex_.find(guid); raidIt != guidToIndex_.end() && raidRefusesHibernate(bots_[raidIt->second], hibPathSv)) return false;
	// #276: `pin on` promises "no auto tasks, no hibernation". Until this guard only the Lua loop's
	// BotDebugPinned table (set by `reload debug,...`, never by `pin on`) exempted a pinned bot, so a
	// bot pinned by name was hibernated by the 30 s hysteresis the moment no anchor was near. Every
	// path is refused here except the ones an operator drove for THIS bot: `/cavebot <bot> hibernate`
	// (path "admin") and a bed sleep (path "bed" -- a pinned bot self-assigns no house visit, so it is
	// only in a bed because `/cavebot <bot> bed` or `house` sent it there). Refused: the Lua
	// hysteresis, hibernateall (which also skips pinned bots up front) and roam. The pin survives an
	// admin hibernate; `wake` brings the bot back still pinned. A party leader's cascade is exempt so
	// it can never split a team: the leader-side check below keeps a leader with a pinned member
	// awake on every non-admin path.
	if (!s_inPartyHibernateCascade && hibPathSv != "admin" && hibPathSv != "bed" && s_debugPinned.count(guid) > 0) {
		notePinHibernateSkip(bot, hibPath);
		return false;
	}
	// #276: a pinned support keeps its party-hunt leader (and so the team) awake, except when the
	// operator hibernates the leader by name -- then the cascade takes the support along.
	if (!s_inPartyHibernateCascade && hibPathSv != "admin" && bot.isPartyHuntLeader && bot.partyHuntId > 0
	    && !s_debugPinned.empty()) {
		if (auto mIt = s_partyHuntMembers.find(bot.partyHuntId); mIt != s_partyHuntMembers.end()) {
			for (uint32_t memberGuid : mIt->second) {
				if (memberGuid != guid && s_debugPinned.count(memberGuid) > 0) {
					notePinHibernateSkip(bot, "leader-of-pinned");
					return false;
				}
			}
		}
	}
	if (!s_inPartyHibernateCascade && !hibExplicit && inViewRefusesHibernate(bot, hibPath)) return false;
	// A resident finishes its fight first (a few seconds after the attacker has left); an operator ends it at once.
	if (bot.resident && isFighting(bot)) {
		if (!hibExplicit) return false;
		endResidentFight(bot);
	}
	// #69: never take a bot off the map in the middle of a trade on an ambient path (its partner is
	// within 2 tiles, so the in-view guard normally refuses first; this also covers inview off).
	if (!s_inPartyHibernateCascade && !hibExplicit && tradeHoldsBot(guid)) return false;
	// #386: an NPC dialogue in flight (see NPC_TALK_HIB_DEFER_MS): defer, bounded, then let it through.
	if (!s_inPartyHibernateCascade && !hibExplicit) {
		const int64_t talkNowMs = OTSYS_TIME();
		auto talkNpc = npcTalkingTo(bot.getPlayer());
		const char* talkVia = "near";
		int64_t replyWindowMs = NPC_TALK_REPLY_WINDOW_MS;
		// #420: no NPC in talk range, but the one the bot last spoke to may still owe it a reply (board).
		if (!talkNpc && (talkNpc = npcTalkingToAway(guid, bot.getPlayer(), talkNowMs)) != nullptr) {
			talkVia = "away";
			replyWindowMs = NPC_TALK_AWAY_REPLY_WINDOW_MS;
		}
		// #433: no NPC holds the bot any more, but a reply to its last line may still be queued.
		if (!talkNpc && (talkNpc = npcReplyQueued(guid, bot.getPlayer(), talkNowMs)) != nullptr) {
			talkVia = "queued";
			replyWindowMs = NPC_TALK_QUEUED_WINDOW_MS;
		}
		if (talkNpc) {
			const int64_t nowMs = talkNowMs;
			// #429: a streak whose asks stopped for longer than the gap ends before a new one starts.
			if (auto old = s_npcTalkHibSince.find(guid);
			    old != s_npcTalkHibSince.end() && nowMs - old->second.lastAskMs > NPC_TALK_HIB_STREAK_GAP_MS) {
				endNpcTalkDefer(old, nowMs, old->second.lastAnyAskMs > old->second.lastAskMs ? "refused" : "no_ask");
			}
			auto& streak = s_npcTalkHibSince[guid];
			const bool fresh = streak.sinceMs == 0;
			if (fresh) {
				streak.sinceMs = nowMs;
				streak.bot = bot.name;
				streak.npc = talkNpc->getName();
				streak.npcId = talkNpc->getID();
				streak.via = talkVia;
			}
			streak.lastAskMs = nowMs;
			streak.lastAnyAskMs = nowMs;
			const auto sayIt = s_botLastSayMs.find(guid);
			const int64_t lastSayMs = sayIt != s_botLastSayMs.end() ? sayIt->second : 0;
			const bool replyPending = lastSayMs > 0 && nowMs - lastSayMs < replyWindowMs;
			const int64_t heldMs = nowMs - streak.sinceMs;
			if (heldMs < NPC_TALK_HIB_DEFER_MS && (replyPending || heldMs < NPC_TALK_MIN_DEFER_MS)) {
				const bool queued = talkVia == std::string_view("queued");
				if (fresh) {
					s_npcTalkHibDeferred++;
					if (queued) {
						streak.queuedLogged = true;
						s_npcTalkHibQueued++;
					}
					botlog::debug("[NPC_TALK] hibernate deferred bot='{}' guid={} npc='{}' path={} at=({},{},{}) lastSayAgo={}ms via={} total={}",
						bot.name, guid, talkNpc->getName(), hibPath, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
						lastSayMs > 0 ? nowMs - lastSayMs : -1, talkVia, s_npcTalkHibDeferred);
				} else if (queued && !streak.queuedLogged) {
					// #433: the NPC dropped the bot's focus while its reply is still queued (before #433 this
					// ended the defer as npc_done and the SayEvent found no player). Once per streak.
					streak.queuedLogged = true;
					streak.via = talkVia;
					s_npcTalkHibQueued++;
					botlog::debug("[NPC_TALK] hibernate held bot='{}' guid={} npc='{}' after={}ms why=reply_queued lastSayAgo={}ms "
						"window={}ms via=queued total={} of deferred={}",
						bot.name, guid, talkNpc->getName(), heldMs, lastSayMs > 0 ? nowMs - lastSayMs : -1,
						NPC_TALK_QUEUED_WINDOW_MS, s_npcTalkHibQueued, s_npcTalkHibDeferred);
				}
				return false;
			}
			if (replyPending) {
				s_npcTalkHibExpired++;
				botlog::debug("[NPC_TALK] hibernate defer-expired bot='{}' guid={} npc='{}' after={}ms (reply still pending, lastSayAgo={}ms) via={} total={} of deferred={}",
					bot.name, guid, talkNpc->getName(), heldMs, nowMs - lastSayMs, talkVia,
					s_npcTalkHibExpired, s_npcTalkHibDeferred);
			} else {
				// The NPC still holds its focus, but its reply has fired: nothing left to land on the bot.
				s_npcTalkHibReleased++;
				botlog::debug("[NPC_TALK] hibernate released bot='{}' guid={} npc='{}' after={}ms why={} lastSayAgo={}ms via={} total={} of deferred={}",
					bot.name, guid, talkNpc->getName(), heldMs, lastSayMs > 0 ? "reply_fired" : "no_say",
					lastSayMs > 0 ? nowMs - lastSayMs : -1, talkVia, s_npcTalkHibReleased, s_npcTalkHibDeferred);
			}
			s_npcTalkHibSince.erase(guid);
		} else if (auto open = s_npcTalkHibSince.find(guid); open != s_npcTalkHibSince.end()) {
			// #429: the NPC no longer holds the bot and owes it nothing: the dialogue is over.
			// #433: "owes it nothing" now includes a queued reply (npcReplyQueued found none), so every
			// npc_done line has lastSayAgo >= NPC_TALK_QUEUED_WINDOW_MS (or -1).
			endNpcTalkDefer(open, talkNowMs, "npc_done");
		}
		s_botNpcDialog.erase(guid);
	} else if (auto open = s_npcTalkHibSince.find(guid); open != s_npcTalkHibSince.end()) {
		endNpcTalkDefer(open, OTSYS_TIME(), std::string("bypassed:") + hibPath);
	}
	audClearFirstActPending(guid); // #125 review
	s_hibernatedAtMs[guid] = OTSYS_TIME(); // #187: wake credits the mana regenerated unseen
	// #104: nobody is watching a bot that hibernates -- finish its deferred rescue jump first.
	// #312 (3): unless somebody is watching its LANDING. The rescue was deferred precisely because the
	// landing is on screen (destSeen=1); flushing it here put the body on that screen for an instant
	// before removeCreature took it off again (#311 arm A: a bot stuck 800 tiles away appeared on the
	// Venore temple and vanished in the same tick). Such a rescue is applied off-world below, once this
	// hibernate is certain to go through: the virtual twin continues from the landing.
	bool rescueOffWorld = false;
	if (s_inViewGuardOn) {
		if (auto pr = pendingRescues_.find(guid); pr != pendingRescues_.end()) {
			refreshAnchorsIfStale(100);
			rescueOffWorld = wouldBeSeenByAnchor(pr->second.dest, 0);
		}
	}
	if (!rescueOffWorld) flushPendingRescue(bot, "hibernate");
	endIceFishSession(bot, "hibernated");
	endTradeForBot(bot, "hibernated"); // #69: explicit hibernate closes the window, refunds minted coins
	clearLootState(bot.guid);
	// BOT_LURE_KITE: a hibernated bot has no Player and its virtual twin models neither
	// behaviour, so both must be dropped here — waking mid-lure with a stale pack timer
	// (or mid-kite with a cursor into a script the virtual sim has since rerolled) is
	// exactly the staleness the per-tick gate stamps guard against.
	clearLureKiteState(bot.guid);
	// BOT_AMBIENT_ROAM. The session erase is load-bearing, not tidiness: doActivityReroll also
	// runs for HIBERNATED bots via virtualAdvanceIdle, so a stale entry would keep suppressing
	// this bot's rerolls and freeze its virtual life permanently. The ledger goes too — a
	// hibernated bot occupies no density, so it owes the roam reserve nothing.
	s_roam.erase(guid);
	s_roamLedger.erase(guid);

	// JITTER DIAGNOSTIC: RAII timer covers all return paths. Threshold 5ms.
	struct HibTimer {
		int64_t start;
		uint32_t guid;
		std::string name;
		~HibTimer() {
			int64_t dt = botMonoMs() - start;
			if (dt > 5) {
				botlog::slow(dt, "[HIB_SLOW] guid={} name={} duration={}ms",
					guid, name, dt);
			}
		}
	};
	HibTimer jitter_h{botMonoMs(), guid, bot.name};
	// Race guard: don't hibernate during death Phase 1 (dyingBots_ holds a strong ref;
	// removeCreature on a despawned creature would corrupt the death state machine).
	if (dyingBots_.count(guid) > 0) return false;

	auto player = bot.getPlayer();

	// Cast viewer guard: never hibernate while viewers are watching. Cascade with party
	// leader+viewer keeps the whole team awake (the cascade runs AFTER this guard so a
	// blocked leader hibernation never triggers member hibernation either).
	// Not for path `bed`: a watched bot lies down like a streamer logging out in bed; the
	// teardown below (disconnectAllCastViewers) ends the cast when the body leaves.
	if (player && player->getCastViewerCount() > 0 && hibPathSv != "bed") {
		// Rate-limit log: once per minute per bot. Lua proximity loop fires at 300ms
		// cadence, so without throttling this spams ~200 lines/min for a single watched bot.
		static std::unordered_map<uint32_t, int64_t> s_lastViewerSkipLog;
		int64_t now = OTSYS_TIME();
		auto &lastLog = s_lastViewerSkipLog[guid];
		if (now - lastLog > 60000) {
			botlog::debug("[BotEngine] hibernateBot: skipping '{}' — has {} cast viewer(s)",
				bot.name, player->getCastViewerCount());
			lastLog = now;
		}
		return false;
	}
	// #263: the leader's cascade below cannot hibernate a support that has cast viewers (the guard
	// above refuses it), so hibernating the leader would leave that support awake under a virtual
	// leader -- it used to leave the party on its next tick. Keep the whole team awake instead.
	if (player && bot.isPartyHuntLeader && bot.partyHuntId > 0 && !s_inPartyHibernateCascade) {
		if (auto mIt = s_partyHuntMembers.find(bot.partyHuntId); mIt != s_partyHuntMembers.end()) {
			for (uint32_t memberGuid : mIt->second) {
				if (memberGuid == guid) continue;
				auto gi = guidToIndex_.find(memberGuid);
				if (gi == guidToIndex_.end()) continue;
				auto memberPlayer = bots_[gi->second].getPlayer();
				if (!memberPlayer || memberPlayer->getCastViewerCount() == 0) continue;
				static std::unordered_map<uint32_t, int64_t> s_lastWatchedMemberLog;
				const int64_t nowMs = OTSYS_TIME();
				auto& lastLog = s_lastWatchedMemberLog[guid];
				if (nowMs - lastLog > 60000) {
					lastLog = nowMs;
					botlog::debug("[PARTY_HIB] kept leader '{}' awake: support '{}' of party #{} has {} cast viewer(s)",
						bot.name, bots_[gi->second].name, bot.partyHuntId, memberPlayer->getCastViewerCount());
				}
				return false;
			}
		}
	}

	// BOT_PARTY_INVITE_RENDEZVOUS trap #10 — a HUMAN-led party member must not hibernate.
	// This guard hole is PRE-EXISTING, not opened by this feature: bot_hibernation.lua's
	// awake-bot branch is purely distance-based (it never reads bot.state), and the suppress
	// below keys on partyHuntId, which human-led members never set. Today's /party members
	// escape only by accident — they stay glued within trailCfg_.followDist of the human, so
	// the Lua loop's nearPlayer test never starts their hysteresis. Walk-in ARMS the hole: an
	// assembling member is deliberately far from the leader for tens of seconds. Hibernating
	// one would strand its Canary membership, because removeCreature(isLogout=false) skips the
	// leaveParty branch — the human would keep a member that is no longer in the world.
	if (s_rvMember.count(guid) > 0
	    || (s_partyLeaderId.count(guid) > 0 && s_botToPartyHunt.count(guid) == 0)) {
		static std::unordered_map<uint32_t, int64_t> s_lastHumanPartySkipLog;
		int64_t nowMs = OTSYS_TIME();
		auto& lastLog = s_lastHumanPartySkipLog[guid];
		if (nowMs - lastLog > 60000) {
			lastLog = nowMs;
			botlog::debug("[BotEngine] hibernateBot: skipping '{}' — human-led party member (assembling={})",
				bot.name, s_rvMember.count(guid) > 0);
		}
		return false;
	}

	// BOT_PARTY_INVITE_RENDEZVOUS §3.7 — reclaim-to-inactive routing. This bot was NEVER logged
	// in before a party conscripted it (findBotsForParty ranks !active candidates, and a party
	// promotes them to active=true). Hibernating it would keep active=true forever and ratchet
	// the logged-in population upward with every party, so send it all the way back out instead.
	//
	// deactivateBot refuses anything that is not IDLE/DWELLING, and an ex-member that rerolled
	// its next task from where it stood is routinely HUNTING or TRAVELING by the time the
	// ordinary reclaim rules reach it — that is the COMMON path, not an edge. So force the
	// preconditions first. releasePartyMemberActivity is what makes this safe: it hands back
	// huntScriptId together with its activeHunts_/activeSpawnGroups_ entries, or we would have
	// traded a population leak for a hunt-reservation leak.
	if (s_reclaimToInactive.count(guid) > 0) {
		releasePartyMemberActivity(bot, "reclaim_to_inactive");
		bot.state = BotAIState::IDLE;
		// #312 (3): a logout, not a hibernate: the in-view rescue held back above has no twin to land.
		if (rescueOffWorld) dropPendingRescue(guid, "reclaim_offworld");
		if (deactivateBot(guid)) {
			s_reclaimToInactive.erase(guid);
			if (audFor(AUD_HIB, guid)) [[unlikely]] {
				botAudBegin("hib", &bot);
				botAudStr("result", "deactivated");
				botAudStr("reason", "reclaim_to_inactive");
				botAudEnd();
			}
			botlog::debug("[BotEngine] reclaim-to-inactive: '{}' deactivated (was never logged in before its party)",
				bot.name);
			return true;
		}
		// Never leave the bot in limbo — a refusal here degrades to ordinary hibernation and
		// keeps the set entry. A nonzero rate on this line means the forced preconditions
		// missed a field deactivateBot checks; it is an implementation bug, not noise.
		botlog::debug("[BotEngine] reclaim-to-inactive refused for '{}' — falling back to hibernate", bot.name);
	}

	// PARTY_HUNT lifecycle coupling (2026-06-14): a support (non-leader) party member must
	// NEVER hibernate on its own — only via the leader's cascade below. Otherwise a support
	// that drifts >100 tiles from the EK hibernates independently (bot_hibernation.lua is not
	// party-aware), then the density wake-cap blocks its proximity re-wake → the ~30s
	// wake/hibernate oscillation that left cast-watched party supports inert. The cascade
	// (set via s_inPartyHibernateCascade RAII) bypasses this so the recursive member-hibernate
	// calls below still work. Dissolve paths clear partyHuntId first, so ex-members hibernate
	// normally. Mirror of the wake-side s_inPartyCascade exemption in shouldGateWake.
	if (!s_inPartyHibernateCascade && !bot.isPartyHuntLeader && bot.partyHuntId > 0) {
		// Closed-loop telemetry: this only fires when a live support drifted >100 tiles from
		// every anchor (bot_hibernation.lua wanted to hibernate it). After Fix C (no AdvStone
		// overlay starving doParty) a healthy support follows the EK and stays in range, so
		// this should be ~0. A steady stream = supports still NOT following (drift) → the EK's
		// distance below tells how far. Rate-limited 60s/guid so a stuck member can't spam.
		static std::unordered_map<uint32_t, int64_t> s_lastPartyHibSuppressLog;
		int64_t nowMs = OTSYS_TIME();
		auto& lastLog = s_lastPartyHibSuppressLog[guid];
		if (nowMs - lastLog > 60000) {
			lastLog = nowMs;
			int32_t leaderDist = -1;
			auto lgIt = s_partyHuntLeaderGuid.find(bot.partyHuntId);
			if (lgIt != s_partyHuntLeaderGuid.end()) {
				auto lbIt = guidToIndex_.find(lgIt->second);
				if (lbIt != guidToIndex_.end()) {
					const auto& lb = bots_[lbIt->second];
					leaderDist = std::max(
						std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(lb.currentPos.x)),
						std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(lb.currentPos.y)));
				}
			}
			botlog::debug("[BotEngine] PARTY_HUNT cohesion: suppressed independent hibernate of support '{}' (party #{}, distToLeader={}) — drift if recurring",
				bot.name, bot.partyHuntId, leaderDist);
		}
		return false;
	}

	// Cascade: party hunt leader → hibernate all members atomically. Snapshot members
	// first since recursive call may mutate maps. NOTE (hibernateAllEligibleBots edge case):
	// if a member is iterated before its leader there, the block above skips it; the leader's
	// cascade then catches it. A member whose leader is somehow NOT in the active set would be
	// left awake — pre-existing, orthogonal to this fix (party assembly keeps leader+members
	// in the same active state; dissolve clears partyHuntId on all members).
	if (player && bot.isPartyHuntLeader && bot.partyHuntId > 0) {
		// BOT_PARTY_INVITE_RENDEZVOUS trap #7: if this leader is mid-assembly, finalize as virtual —
		// drop the record and the members' s_rvMember entries BEFORE the cascade runs. Order is
		// load-bearing: the human-led/assembling guard earlier in this function does NOT check
		// s_inPartyHibernateCascade, so with the record still intact the cascade's recursive
		// member-hibernates would be REFUSED, stranding members walking toward a leader that has
		// left the world.
		for (auto aIt = s_partyAssembly.begin(); aIt != s_partyAssembly.end();) {
			if (aIt->second.kind == RvKind::BOT_LED_HUNT && aIt->second.partyHuntId == bot.partyHuntId) {
				for (const auto& m : aIt->second.members) s_rvMember.erase(m.guid);
				botlog::debug("[BotEngine] [PARTYRV] assembly #{} kind=bot finalized-as-virtual "
					"(leader '{}' hibernating mid-assembly)", aIt->first, bot.name);
				s_prv.asmFinalizedVirtual++;
				aIt = s_partyAssembly.erase(aIt);
			} else {
				++aIt;
			}
		}

		// BOT_PARTY_LEAK_FIX: tear the Canary party down HERE, while the leader Player is still
		// reachable and before the members hibernate. Wake rebuilds it via materializeCanaryParty,
		// so the invariant dissolveVirtualPartyHunt relies on (a virtual party owns no Canary
		// Party) holds again.
		dematerializeCanaryParty(bot.partyHuntId, "leader_hibernate");
		std::vector<uint32_t> members;
		auto memberIt = s_partyHuntMembers.find(bot.partyHuntId);
		if (memberIt != s_partyHuntMembers.end()) {
			members = memberIt->second;
		}
		// RAII: bypass the member-hibernate block for the duration of the cascade only, so the
		// recursive hibernateBot(memberGuid) calls actually hibernate the members. Unwinds the
		// flag on any return/throw (same pattern as the wake-side CascadeGuard).
		struct HibernateCascadeGuard {
			HibernateCascadeGuard() { s_inPartyHibernateCascade = true; }
			~HibernateCascadeGuard() { s_inPartyHibernateCascade = false; }
		} _hibCascadeGuard;
		for (uint32_t memberGuid : members) {
			if (memberGuid != guid) hibernateBot(memberGuid);
		}
	}

	// #312 (3): this hibernate goes through now; the in-view deferred rescue held back above lands
	// off-world (bot.currentPos = its landing), and the body leaves from where it actually stands.
	if (rescueOffWorld) applyPendingRescueOffWorld(bot, "hibernate");
	// #392: a journey mid #383-ladder goes to the virtual twin, which has no ladder: log its result now.
	travelLoopHandOffToVirtual(bot);

	if (player) {
		// Reset stuck floor-change state (resuming mid-step on wake would crash).
		if (bot.fcState == FloorChangeState::STEPPING_ON) {
			bot.fcState = FloorChangeState::SCANNING;
		}

		// Clear stale walk + follow + attack state before pool insert. The Player object
		// survives hibernation in the pool — without this cleanup, the woken bot would
		// resume mid-walk from a NEW position (virtualPos differs from pre-hibernate pos),
		// emitting inconsistent MapWalk packets that desync nearby spectator clients.
		// Same established pattern as d32629871 / f71539ad7 / 8ce6cd0fb teleport cleanups.
		if (!player->listWalkDir.empty()) {
			player->listWalkDir.clear();
			player->stopEventWalk();
		}
		player->setFollowCreature(nullptr);
		player->setAttackedCreature(nullptr);
		bot.hasWalkTarget = false;
		bot.pendingNavDest.clear();
		// A hibernating bot abandons whatever it was walking to, so it must also hand back any
		// NPC approach-tile claim — otherwise that counter spot stays blocked for the full
		// reservation TTL for a visit that will never happen.
		clearPlannerWalk(bot.guid);
		// Same for a fishing trip: the virtual simulator has no fishing phase, and its DWELLING
		// handler is a pure dwellUntil timer, so a hibernated bot carrying a session-length
		// dwellUntil would sit idle for minutes. clearFishingRun puts that back to normal.
		clearFishingRun(bot.guid);
		clearIdleDefense(bot, "hibernate"); // #171: a hibernating bot drops its fight and the huntTargetId it set
		// House / shrine visits are carried into hibernation by the virtual twin rather than
		// cancelled (see hibernateHouseVisit). These run before the walk state below is cleared
		// and while the Player is still in the world (dummy training must stop here).
		hibernateHouseVisit(bot);
		endSpar(bot.guid, "hibernate"); // #87
		// #256: a hibernating raid member leaves the raid. The membership used to survive the sleep: the
		// session was never erased, its victim stayed "already targeted" and the skull reservation leaked.
		leaveGang(bot.guid, "hibernate");
		hibernateShrineVisit(bot);
		hibernateEventRun(bot); // seasonal event run -> its virtual twin (bot_event.cpp)
		raidOnHibernate(bot); // On the way to a boss raid -> a timer
		bot.followingCityRoute = false;
		bot.cityRouteWps.clear();
		bot.cityRouteIdx = 0;
		bot.hasFleeTarget = false;
		bot.fleeDirectional = false;

		// Adv Stone exercise training: stop the Lua exerciseTrainingEvent loop and clear
		// the in-state flag so the live AI re-fires useItemEx on the next wake. The Lua
		// loop self-terminates anyway when the Player leaves g_game, but doing it
		// explicitly here ensures setTraining(false) reaches the loop while the Player
		// is still in-world. No-op fast path when training isn't active.
		stopAdvStoneTrainingIfActive(bot);

		// Cast viewers share the Player pointer via weak_ptr; disconnect them BEFORE
		// destroying the Player to avoid null-deref on next packet (see player.hpp:1683).
		player->disconnectAllCastViewers();
		player->setCastBroadcasting(false);
		// JITTER FIX: async DELETE — sync executeQuery on dispatcher caused multi-second
		// stalls when MySQL was slow. In-memory disconnect already complete; DB cleanup async.
		g_botDatabaseTasks().execute(fmt::format("DELETE FROM `cast_broadcasters` WHERE `player_id`={}", guid));

		// CRITICAL: set loginPosition before removeCreature(false). The isLogout=false
		// branch at player.cpp:11487 skips the loginPosition update, and
		// iologindata_save_player.cpp:218 saves loginPosition into the DB position
		// columns — so wake position would be stale otherwise (only matters if the
		// pool is lost across a server restart and we fall back to DB load).
		auto pos = player->getPosition();
		player->loginPosition = rescueOffWorld ? bot.currentPos : pos; // #312: the rescue's landing

		// BOT_PARTY_INVITE_RENDEZVOUS §3.9a: drop any pending party invitation BEFORE leaving
		// the world. removeCreature(player, false) passes isLogout=false, which skips the
		// Player::onRemoveCreature branch that would otherwise run clearPartyInvitations() —
		// so the inviting party keeps an inviteList entry holding a shared_ptr to a bot that
		// is no longer in the world. Party::empty() counts invites, so such a party can also
		// never disband. clearPartyInvitations() is public and calls removeInvite on each
		// party, which disbands one left empty.
		// The CLEANUP is unconditional (clearPartyInvitations walks a normally-empty vector, so
		// this is free). Only the LOG is gated, on the one signal we own cheaply: invitePartyList
		// has no public size accessor and we deliberately do not add one for a log line, so an
		// invite that exists outside our tracking (e.g. one that landed while
		// botPartyInviteEnable was false) is still cleaned — just not counted.
		player->clearPartyInvitations();
		if (s_pendingInvites.erase(guid) > 0) {
			s_prv.staleCleared++;
			botlog::debug("[BotEngine] [PINVITE] stale-cleared: bot='{}' site=hibernateBot", bot.name);
		}

		// Capture STRONG ref into the hibernation pool BEFORE removeCreature/removePlayer
		// release the maps' refs. This keeps the Player object alive (with all inventory,
		// stats, conditions, etc.) so wakeBot can re-link without a DB load. Pre-v5 we
		// destroyed the Player and re-loaded from DB on wake — that synchronous I/O on
		// the game thread was the root cause of map-tile lag during fast traversal.
		hibernationPool_[guid] = player;
		g_game().setPlayerAway(player, true); // still online in VIP lists and for private messages

		// #275: count (both switch arms) a body leaving a screen someone is looking at.
		if (!currentAnchorPts_.empty()) {
			const InViewHit seen = inViewOf(pos, 0, player->getID()); // #312: not through its own (ex-)camera
			if (seen.any) {
				if (hibExplicit) {
					s_inView60s.vanishExplicit++;
				} else {
					s_inView60s.vanish++;
				}
				botlog::debug("[INVIEW] hibernate vanish path={} guard={} bot='{}' at=({},{},{}) anchor=({},{},{})", hibPath,
					s_inViewGuardOn ? "on" : "off", bot.name, pos.x, pos.y, pos.z, seen.who.x, seen.who.y, seen.who.z);
			}
		}
		s_inViewWalkIn.erase(guid);

		// #423: removeCreature(isLogout=false) does NOT save a bot (player.cpp skips it since fb190f257:
		// the save then ran on every hibernate, 3866/24h), and nothing else ever saves a pooled Player --
		// the server save and the shutdown save walk g_game().getPlayers(). So a trade, loot or a purchase
		// stayed out of the DB until a logout that never comes. Save here only when the persisted state
		// changed since the last known save, through the save queue: an online bot goes to
		// SaveManager::schedulePlayer, which always runs a bot's save on the thread pool (perf tier
		// 1-F/1-G), never on the dispatcher. The pool's strong ref keeps the Player alive for it.
		{
			const BotSaveFp fp = botSaveFingerprint(player);
			const uint8_t dirty = botSaveDirty(guid, fp, /*countSeeded=*/true);
			if (dirty != 0) {
				const std::string itemsTag = botSaveItemsTag(guid, fp, dirty); // #434: before the baseline moves
				g_saveManager().savePlayer(player);
				s_botSavedFp[guid] = fp;
				s_botSave60sHib++;
				botlog::debug("[BOT_SAVE] hibernate bot='{}' why={} path=async{}", bot.name, botSaveWhy(dirty), itemsTag);
			} else {
				s_botSave60sHibClean++;
			}
		}

		// removeCreature with isLogout=false skips Lua onLogout events and, for a bot, the save in
		// Player::onRemoveCreature (#423: the save above replaces it, when there is anything to save).
		g_game().removeCreature(player, false);
		g_game().removePlayer(player);
		player->setOnline(false);
		botGuildOnlineSync(player, "hibernate"); // #435: removeCreature(isLogout=false) leaves the guild list alone
		bot.playerRef = std::weak_ptr<Player>();  // weak_ptr stays valid via pool's strong ref

		botlog::debug("[BotEngine] Hibernated bot '{}' at ({},{},{}) (pool size={})",
			bot.name, pos.x, pos.y, pos.z, hibernationPool_.size());
	} else {
		botlog::debug("[BotEngine] Hibernated bot '{}' (no player ref)", bot.name);
	}

	setBotHibernated(bot, true);
	clearWalkDesync(guid); // #144: no queue to judge while off-world
	// BOT_TEST_HARNESS: `hib` record for a WATCHED bot (refusals are not recorded: a camera'd bot
	// is refused every 300 ms by the proximity loop and would flood the stream).
	if (audFor(AUD_HIB, guid)) [[unlikely]] {
		botAudBegin("hib", &bot);
		botAudStr("result", "ok");
		botAudInt("pool", static_cast<int64_t>(hibernationPool_.size()));
		botAudInt("cascade", s_inPartyHibernateCascade ? 1 : 0);
		botAudInt("anchors", static_cast<int64_t>(currentAnchorPts_.size()));
		botAudEnd();
	}
	// VT_LAG false-positive fix (2026-06-08): reset the per-bot virtualTick timestamp on
	// awake→hibernated transition. Without this, the next virtualTick visit would
	// compute per_bot_elapsed = (now - last-hibernated-visit), which spans the entire
	// awake period — firing a spurious VT_LAG even though the bot was alive being played.
	lastVirtualAdvanceMs_[guid] = OTSYS_TIME();
	// Keep bot.active = true so the population scheduler treats hibernated bots as
	// "occupied" (already in the population) and doesn't pick them as activation
	// candidates. The tick loop has an explicit `if (bot.hibernated) continue;`
	// gate to skip them, and processBot's null-player check is bypassed by that gate.
	return true;
}

bool BotEngine::wakeBot(uint32_t guid) {
	if (debugIsolateRefuses(guid, "wake")) {
		return false;
	}
	// BOT_CSV: same refusal as activateBot. Wake is the hibernation path's own entry and
	// does not necessarily pass through activateBot, so both must be guarded or the
	// population/wake route would still materialize bots onto poisoned data.
	if (dataPoisoned_) {
		const int64_t now = OTSYS_TIME();
		if (lastPoisonLogMs_ == 0 || now - lastPoisonLogMs_ >= 60000) {
			lastPoisonLogMs_ = now;
			botlog::error("[BOT_CSV] REFUSING bot {}: authored data failed to load ({})",
				"wake", dataPoisonReason_);
		}
		return false;
	}
	auto it = guidToIndex_.find(guid);
	if (it == guidToIndex_.end()) return false;

	auto &bot = bots_[it->second];
	if (!bot.hibernated) return false;

	// BOT_LIVENESS (2026-06-13): consume the wake-path flag (read + reset to the default
	// true) at the top so nested cascade wakes don't inherit a stale value by accident —
	// the cascade loop re-asserts `proximityWake` explicitly before each member wake.
	const bool proximityWake = s_proximityWake;
	s_proximityWake = true;
	// #315: an `inview test` hook wake (see s_inViewTestWakeGuid): ambient to the in-view guard, but past
	// the test scope, the settle window, the density backoff and the cap. Single-shot like the flag above.
	const bool ivTest = s_inViewTestWakeGuid != 0 && s_inViewTestWakeGuid == guid;
	s_inViewTestWakeGuid = 0;

	// #27: a bot asleep in a bed stays asleep until its timer (tickRealismTimers) or an explicit
	// wake (admin, cast viewer, party: s_forceWakeGuid) gets it up. Proximity offers are refused
	// silently -- the Lua monitor re-offers every 300 ms. s_forceWakeGuid is consumed here on refusal
	// for the same reason shouldGateWake consumes it: a stale bypass must not leak to another wake.
	if (bedSleepRefusesWake(bot)) {
		if (s_forceWakeGuid != guid) {
			return false;
		}
	}

	// A hibernated bot on a house tile it could not walk out of (or in a house no bot owns) is
	// moved to the house's exit position before any landing is chosen -- unseen, so the in-view guard
	// places it like any other wake.
	houseExitOnWake(bot);

	// #463: a bot a trade delivery has just walked off screen and logged out is not woken again by the
	// plain proximity offer (round 17: hibernated 16:01:54.661, proximity-woken 0.2 s later). Refused
	// silently like the bed gate (the Lua monitor re-offers); named, cast, roam, burst and party wakes pass.
	if (proximityWake && !ivTest && !s_inPartyCascade && s_forceWakeGuid != guid && s_roamWakeGuid != guid) {
		if (const auto h = s_tradeRewakeHoldUntil.find(guid); h != s_tradeRewakeHoldUntil.end()) {
			if (OTSYS_TIME() < h->second) {
				++s_tradeRewakeHeld;
				return false;
			}
			s_tradeRewakeHoldUntil.erase(h);
		}
		// #473: a sleeping bot that quoted a deal by PM is not woken by the plain proximity offer while the
		// quote holds (round 18: quoted, proximity-woken 1 s later, then `yes` -> refused not_hibernated).
		// Logged once per hold as `[TRADE_DELIVERY] hold_wake` (bot_trade.cpp).
		if (tradeQuoteHoldsWake(guid)) {
			return false;
		}
	}

	// #255: test-scope switch. With wake proximity OFF only explicit wakes pass; see
	// s_wakeProximityOn for the source list. Placed before the density backoff and the gate, so a
	// suppressed offer neither stamps a backoff nor rotates the bot's LRU slot.
	if (!s_wakeProximityOn) [[unlikely]] {
		const char* allow = nullptr;
		if (s_forceWakeGuid == guid) {
			allow = "forced";
			s_wakeProx60s.forced++;
		} else if (s_inPartyCascade) {
			allow = "cascade";
			s_wakeProx60s.cascade++;
		} else if (s_debugPinned.count(guid)) {
			allow = "pinned";
			s_wakeProx60s.pinned++;
		} else if (bedWakeForce_) {
			allow = "bed";
			s_wakeProx60s.bed++;
		} else if (s_assistWakeGuid == guid) {
			allow = "assist"; // #80: an ally the operator named in `guilds assisttest`
			s_wakeProx60s.forced++;
		} else if (ivTest) {
			allow = "inviewtest"; // #315: a bot the operator named in `inview test`
			s_wakeProx60s.forced++;
		}
		if (!allow) {
			const bool roam = s_roamWakeGuid == guid;
			if (roam) {
				s_wakeProx60s.roam++;
			} else if (proximityWake) {
				s_wakeProx60s.prox++;
				s_wakeProx60s.proxBots.insert(guid);
			} else if (s_burstCenterValid) {
				s_wakeProx60s.burst++;
			} else {
				s_wakeProx60s.other++;
			}
			// Same single-shot discipline as the density backoff above: neither flag names this
			// guid, so a set one is stale and must not survive into the next, unrelated wake.
			s_forceWakeGuid = 0;
			s_roamWakeGuid = 0;
			// Throttled to one record per bot per WAKEPROX_AUD_EVERY_MS: the Lua loop re-offers every
			// nearby bot every 300 ms, and `audit watch *` promises low-rate kinds only (measured
			// unthrottled: 38008 records in 5 min = ~127 synchronous writes/s).
			if (audFor(AUD_WAKE, guid)) [[unlikely]] {
				const int64_t nowMs = OTSYS_TIME();
				int64_t& next = s_wakeProxAudNext[guid];
				if (nowMs < next) return false;
				next = nowMs + WAKEPROX_AUD_EVERY_MS;
				botAudBegin("wake", &bot);
				botAudStr("result", "suppressed");
				botAudStr("path", roam ? "roam" : (proximityWake ? "prox" : (s_burstCenterValid ? "burst" : "other")));
				botAudEnd();
			}
			return false;
		}
	}

	if (bot.resident) { // Its own places, limits and view check
		const bool asked = s_forceWakeGuid == guid || s_debugPinned.contains(guid) || (!proximityWake && !s_burstCenterValid && s_roamWakeGuid != guid);
		s_forceWakeGuid = 0;
		s_roamWakeGuid = 0;
		s_assistReserveGuid = 0;
		return wakeResident(bot, asked);
	}

	// #261 settle window after `wakeproximity on` (see s_wakeProxSettle): a bot suppressed while off
	// wakes only out of view. Same single-shot flag discipline as the blocks around it.
	if (s_wakeProximityOn && !s_wakeProxSettle.empty()) [[unlikely]] {
		if (OTSYS_TIME() >= s_wakeProxSettleUntilMs) {
			botlog::debug("[WAKEPROX] settle window over: {} bot(s) never woke out of view (normal wakes from now)",
				s_wakeProxSettle.size());
			s_wakeProxSettle.clear();
		} else if (proximityWake && !s_inPartyCascade && s_forceWakeGuid != guid && s_roamWakeGuid != guid && !ivTest
		           && s_wakeProxSettle.count(guid)) {
			refreshAnchorsIfStale(100);
			if (wouldBeSeenByAnchor(bot.currentPos, WAKE_VISIBLE_MARGIN)) {
				s_wakeProxSettleHeld60s++;
				s_wakeProxSettleHeldBots.insert(guid);
				s_forceWakeGuid = 0;
				s_roamWakeGuid = 0;
				return false;
			}
		}
	}

	// #115: density-gate backoff. The Lua proximity monitor (bot_hibernation.lua, every 300 ms)
	// offers every hibernated bot within 100 tiles of a player, and while a density ring is full
	// each offer was refused anew: baseline B2 (bl_b2r) 11119 gated records in 234 s from 70 bots,
	// census "wakeTried60s=1830 wakeGated60s=1821 wakeGranted60s=9". After a refusal the same bot
	// is not re-offered to the gate for DENSITY_BACKOFF_MS (5 s). Per bot that is <= 0.2 gate calls/s
	// instead of up to 2.3/s (bl_b2r's busiest bot: 529 refusals in 234 s). A ring slot frees when an
	// awake bot walks out of the ring or the player moves -- awake bots near a player do not
	// hibernate, so there is no cheaper "slot freed" event to listen for -- and the cost is that such
	// a slot is refilled up to 5 s later. LRU order among candidates is unchanged: a deferred bot
	// keeps its lastWakeAttemptMs. Only the plain proximity path backs off: forced, roam,
	// party-cascade and party-hunt wakes, and teleport bursts (proximityWake=false), always reach
	// shouldGateWake exactly as before.
	const bool densityBackoffEligible = proximityWake && !s_inPartyCascade
		&& s_forceWakeGuid != guid && s_roamWakeGuid != guid && bot.partyHuntId == 0
		&& s_assistReserveGuid != guid // #80: an assist wake with reserve left is not backed off
		&& !ivTest;                      // #315: the test hook triggers at will
	if (densityBackoffEligible) {
		const auto bo = s_densityBackoff.find(guid);
		if (bo != s_densityBackoff.end() && OTSYS_TIME() < bo->second) {
			// Keep shouldGateWake's single-shot discipline: both flags are consumed by every gate
			// decision, and this is one. Neither names this guid (checked above), so a set flag
			// is stale and must not survive into the next, unrelated wake.
			s_forceWakeGuid = 0;
			s_roamWakeGuid = 0;
			wakeDeferred60s_++;
			return false;
		}
	}

	// #275 in-view guard (see s_inViewGuardOn). Decided after the density BACKOFF (a bot the cap just
	// refused is not re-planned for DENSITY_BACKOFF_MS: measured 1246 staging searches/min at the Thais
	// depot with the plan ahead of it) and BEFORE the gate itself, so a held offer reserves no ring
	// slot; the plan is applied only once the gate grants the wake. `ivAmbient` = a
	// wake nobody asked for by name: the Lua proximity loop, a teleport burst, roam, and the party
	// cascade of either. Explicit wakes (camera by name, /cavebot wake, pins, bed timers) are not held.
	// #315: a test hook wake is ambient even for a pinned bot -- the guard is what it tests.
	const bool ivForced = !ivTest && (s_forceWakeGuid == guid || s_debugPinned.count(guid) > 0 || bedWakeForce_);
	const bool ivBurst = !proximityWake && s_burstCenterValid;
	const bool ivRoam = s_roamWakeGuid == guid;
	const bool ivCascade = s_inPartyCascade;
	const bool ivAmbient = !ivForced && (proximityWake || ivBurst || ivRoam);
	const char* ivPath = ivTest ? "test"
		: (ivRoam ? "roam" : (ivCascade ? "cascade" : (ivBurst ? "burst" : (proximityWake ? "prox" : "explicit"))));
	if (ivTest) s_inView60s.testWakes++;
	// #315 (2): a party-hunt SUPPORT offered on its own (state PARTY: the Lua loop offers each bot alone).
	// This very wake co-wakes its party below (the cascade), and the cascade would stage the member like
	// any other -- so plan it the cascade's way instead of holding it as an unplaceable PARTY bot. The
	// #312 pre-check below still holds the whole party when another member cannot be placed off screen.
	const bool ivPartyOwn = !ivCascade && bot.state == BotAIState::PARTY && bot.partyHuntId > 0 && !bot.isPartyHuntLeader
		&& s_botToPartyHunt.count(guid) > 0 && !(!s_wakeProximityOn && s_wakeProxStrict);
	InViewPlan ivPlan;
	bool ivNatural = false;
	InViewWalkIn ivPre;
	if (ivAmbient && s_inViewGuardOn) {
		refreshAnchorsIfStale(100);
		const InViewHit hit = currentAnchorPts_.empty() ? InViewHit {} : inViewOf(bot.currentPos, WAKE_VISIBLE_MARGIN);
		// #312: a hold whose reason is not this bot's own tile (its landing, a party member) backs off
		// even while that tile is off screen; re-planning every 300 ms offer would only repeat it.
		if (!ivCascade) {
			if (auto oh = s_inViewHoldOtherUntil.find(guid); oh != s_inViewHoldOtherUntil.end()) {
				if (OTSYS_TIME() < oh->second) {
					s_inView60s.held++;
					s_inView60s.heldBots.insert(guid);
					s_forceWakeGuid = 0;
					s_roamWakeGuid = 0;
					return false;
				}
				s_inViewHoldOtherUntil.erase(oh);
			}
		}
		if (hit.stale) {
			if (bot.state == BotAIState::TRAVELING && bot.travelPhase == "teleported") {
				// Just off the boat/carpet: appearing on the dock with the travel effect is exactly what
				// an NPC passage looks like (modules.lua sends CONST_ME_TELEPORT at the destination).
				ivNatural = true;
			} else {
				const int64_t ivNow = OTSYS_TIME();
				auto holdIt = ivCascade ? s_inViewHoldUntil.end() : s_inViewHoldUntil.find(guid);
				const bool backingOff = holdIt != s_inViewHoldUntil.end() && ivNow < holdIt->second;
				if (!backingOff) {
					// #315 (1): only this wake's own plan may use a teleport arrival (allowTp), never a
					// cascade member's: one arrival per landing per gap could not be kept across a party.
					ivPlan = planInViewWalkIn(bot, bot.currentPos, ivCascade || ivPartyOwn, !ivCascade && !ivPartyOwn);
				}
				if (ivPlan.at.x == 0 && !ivCascade) {
					// HOLD: stay hibernated (as invisible as before); the virtual life goes on.
					s_inView60s.held++;
					s_inView60s.heldBots.insert(guid);
					if (!backingOff) {
						// #315 (4): a real wake's failed search (the hold is final for this offer).
						if (ivPlan.searched) s_inView60s.stageFails++;
						if (ivPlan.tpCooling) s_inView60s.tpArriveCool++;
						s_inViewHoldUntil[guid] = ivNow + INVIEW_HOLD_BACKOFF_MS;
						int64_t& logNext = s_inViewHoldLogNext[guid];
						// #492: a bot in a virtual house visit whose interior is on screen stays put
						// (bot_inview.cpp counts a house visit as busy: never staged).
						const bool vhouseHeld = isVirtualHouseRun(guid);
						if (vhouseHeld) vhouse5m_.held++;
						if (vhouseHeld && ivNow >= logNext) {
							const auto& vr = s_houseRuns.at(guid);
							botlog::debug("[VHOUSE] wake bot='{}' guid={} house={} mode={} action=held path={} anchor=({},{},{})",
								bot.name, guid, vr.houseId, houseModeName(vr.mode), ivPath, hit.who.x, hit.who.y, hit.who.z);
						}
						if (ivNow >= logNext) {
							s_inView60s.holdStarts++;
							logNext = ivNow + 30000;
							botlog::debug("[INVIEW] wake held path={} bot='{}' at=({},{},{}) anchor=({},{},{}) state={} "
								"phase={} travel='{}' adv={} tp={} (no off-screen walk-in; re-offered in {}s)",
								ivPath, bot.name, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, hit.who.x, hit.who.y,
								hit.who.z, static_cast<int>(bot.state), static_cast<int>(bot.huntPhase), bot.travelPhase,
								bot.advStoneActive ? 1 : 0, ivPlan.tpCooling ? "cooling" : "none", INVIEW_HOLD_BACKOFF_MS / 1000);
						}
					}
					s_forceWakeGuid = 0;
					s_roamWakeGuid = 0;
					return false;
				}
				if (ivPlan.at.x != 0) {
					ivPre.target = bot.currentPos;
					ivPre.wasDwelling = bot.state == BotAIState::DWELLING;
					ivPre.dwellUntil = bot.dwellUntil;
					ivPre.hadWalk = bot.state == BotAIState::IDLE && bot.hasWalkTarget;
					ivPre.walkTarget = bot.walkTarget;
					ivPre.poi = bot.currentPOI;
					ivPre.pendingNavDest = bot.pendingNavDest;
					if (auto lk = s_depotLockerRerollTime.find(guid); lk != s_depotLockerRerollTime.end()) {
						ivPre.lockerUntil = lk->second;
					}
				}
			}
		}
		// #312 (4): this wake will co-wake its party (the cascade below), and a cascade member cannot be
		// held on its own -- a party is never split. So the decision is made for the whole party here:
		// every hibernated member an anchor can see must have an off-screen walk-in (each is staged on
		// its own by the cascade, across a floor change if its floor is all on screen); if one has none,
		// THIS wake is held and the party stays hibernated together, as invisible as it already is.
		// Not under the strict test scope, where no cascade runs.
		if (!ivCascade && !currentAnchorPts_.empty() && !(!s_wakeProximityOn && s_wakeProxStrict)
		    && s_botToPartyHunt.count(guid) > 0) {
			if (const BotState* blocker = inViewCascadeBlocker(guid)) {
				const int64_t ivNow = OTSYS_TIME();
				s_inView60s.held++;
				s_inView60s.cascadeHeld++;
				s_inView60s.heldBots.insert(guid);
				s_inViewHoldOtherUntil[guid] = ivNow + INVIEW_HOLD_BACKOFF_MS;
				int64_t& logNext = s_inViewHoldLogNext[guid];
				if (ivNow >= logNext) {
					s_inView60s.holdStarts++;
					logNext = ivNow + 30000;
					const InViewHit bh = inViewOf(blocker->currentPos, WAKE_VISIBLE_MARGIN);
					botlog::debug("[INVIEW] wake held path={} reason=cascade bot='{}' party=#{} member='{}' member_at=({},{},{}) "
						"anchor=({},{},{}) member_state={} phase={} (no off-screen walk-in for the member; re-offered in {}s)",
						ivPath, bot.name, s_botToPartyHunt[guid], blocker->name, blocker->currentPos.x, blocker->currentPos.y,
						blocker->currentPos.z, bh.who.x, bh.who.y, bh.who.z, static_cast<int>(blocker->state),
						static_cast<int>(blocker->huntPhase), INVIEW_HOLD_BACKOFF_MS / 1000);
				}
				s_forceWakeGuid = 0;
				s_roamWakeGuid = 0;
				return false;
			}
		}
	}

	// #386 (#371): the wakes the z-aware floor rule applies to (see wakeZReachable): the DISTANCE wakes, i.e.
	// the Lua proximity loop and the teleport burst. Explicit, roam and party-cascade wakes never pass it.
	const bool zRuleWake = s_wakeZRuleOn && !ivForced && (proximityWake || ivBurst) && !ivRoam && !ivCascade;
	// A landing the rule rejected (below) holds this bot for WAKEZ_LANDING_HOLD_MS: the Lua loop re-offers it
	// every 300 ms, and the same choice would only be made again. Before the gate, so it reserves no slot.
	if (zRuleWake && !s_wakeZLandingHoldUntil.empty()) [[unlikely]] {
		if (auto zh = s_wakeZLandingHoldUntil.find(guid); zh != s_wakeZLandingHoldUntil.end()) {
			if (OTSYS_TIME() < zh->second) {
				s_forceWakeGuid = 0;
				s_roamWakeGuid = 0;
				return false;
			}
			s_wakeZLandingHoldUntil.erase(zh);
		}
	}

	// Liveness diagnostics (2026-06-09): count this as a "tried" wake. Pre-gate so
	// gated/granted/silently-failed all sum from this baseline. tried - gated - granted
	// in the [PROXIMITY] periodic log = silent failures (chooseWakePosition / placement).
	wakeTried60s_++;

	// PERF_INVESTIGATION_2026-05-24 Phase B (2026-06-01): density-capped wake gate.
	// shouldGateWake refreshes the anchor cluster cache if stale (≥100ms), updates
	// bot.lastWakeAttemptMs unconditionally for LRU fairness, and returns true when
	// a ring cap blocks this wake. Party cascade wakes bypass the cap via the
	// s_inPartyCascade thread_local (set by the cascade loop below). The cap reserves
	// the counter slot inline on grant, so back-to-back wakes in the same dispatcher
	// burst see the updated counts.
	refreshAnchorsIfStale(100);
	// #315: the test hook's wake passes the cap (its guard decision above was made as an ambient one).
	// #480 (bed): so does a bed sleeper's timed wake. A sleeper is frozen (no virtual sim), so a refused
	// wake keeps it in bed: the hard no-wake band refused every 5 s retry of a sleeper 789 tiles from
	// the nearest player (192 refusals, slept 2008 s of a rolled 1046 s) until the anchor set changed.
	// It is an explicit wake like `bed wake` (forceBedWake sets s_forceWakeGuid); the in-view guard
	// already treats it as forced. Far from every player the woken bot hibernates again normally.
	if (ivTest || bedWakeForce_) s_forceWakeGuid = guid;
	if (shouldGateWake(guid)) {
		wakeGated60s_++;
		if (densityBackoffEligible) {
			s_densityBackoff[guid] = OTSYS_TIME() + DENSITY_BACKOFF_MS;
		}
		// BOT_TEST_HARNESS: a density-capped wake is exactly the "why did nobody walk in" answer.
		if (audFor(AUD_WAKE, guid)) [[unlikely]] {
			botAudBegin("wake", &bot);
			botAudStr("result", "gated");
			botAudStr("path", proximityWake ? "prox" : (s_burstCenterValid ? "burst" : "explicit"));
			botAudEnd();
		}
		return false;
	}

	// #312 (1): what a landing hold below restores (the plan's rewind and chooseWakePosition's walk-back
	// both move these indices).
	const auto ivIdxHunt = bot.huntWaypointIdx;
	const auto ivIdxAdv = bot.advStoneRouteIdx;
	const auto ivIdxCity = bot.cityRouteIdx;
	// #275: granted -- apply the in-view walk-in plan's index rewind (atomically with the placement,
	// the same contract as chooseWakePosition's walk-back).
	if (ivPlan.at.x != 0) {
		if (ivPlan.rewind == 1) bot.huntWaypointIdx = ivPlan.idx;
		if (ivPlan.rewind == 2) bot.advStoneRouteIdx = static_cast<uint16_t>(ivPlan.idx);
		if (ivPlan.rewind == 3) bot.cityRouteIdx = ivPlan.idx;
		s_inViewHoldUntil.erase(guid);
	} else if (ivPlan.searched) {
		s_inView60s.stageFails++; // #315 (4): a cascade member whose search failed (it is never held)
	}

	// JITTER DIAGNOSTIC: RAII timer covers all return paths in the heavy body below.
	// Threshold-gated at 5ms — single pool-hit should be sub-ms typically.
	struct WakeTimer {
		int64_t start;
		uint32_t guid;
		std::string name;
		const char* cause;  // mutated to "db_load" inside slow path
		~WakeTimer() {
			int64_t dt = botMonoMs() - start;
			if (dt > 5) {
				botlog::slow(dt, "[WAKE_SLOW] guid={} name={} duration={}ms cause={}",
					guid, name, dt, cause);
			}
			s_wakeBurstAccumMs += dt;
			s_wakeBurstCount++;
			if (dt > s_wakeBurstMaxSingleMs) s_wakeBurstMaxSingleMs = dt;
		}
	};
	WakeTimer jitter_t{botMonoMs(), guid, bot.name, "pool_hit"};

	// Capture virtual position BEFORE materialize — the v2 simulator may have advanced
	// bot.currentPos far beyond what's in the DB (5-min position-save throttle), e.g.
	// AdvStone trip dwelling in dungeon while DB still has the Edron boat position.
	Position virtualPos = bot.currentPos;

	std::shared_ptr<Player> player;

	// Fast path: pull Player out of the hibernation pool (zero DB I/O). The Player object
	// is the SAME one that was hibernated — all inventory/stats/conditions preserved.
	auto poolIt = hibernationPool_.find(guid);

	// #312 (1): the landing is decided while the bot is still in the pool, so a landing the guard never
	// approved can still be re-planned or held. chooseWakePosition moves a bot whose virtual tile is unsafe
	// (route walk-back, the near-tile rings, the temple) or whose plan tile is occupied (ring spread), and
	// that move can put it on an anchor's screen (#311 arm A: Fylerian Baloy, 13 -> 7 tiles from the
	// anchor, plan=none). Same inputs as before (the hibernated bot has no Player ref either way); the DB
	// fallback path below keeps its own post-load choice.
	Position placeAt;

	// #386 (#371): the floor rule, re-checked on the LANDING. The bot passed it where it was; a landing on
	// another floor (a route walk-back to an upstream node, the temple fallback) must pass it too.
	auto landingZOk = [&](const Position& p) -> bool {
		if (ivBurst) {
			return wakeZReachable(s_burstCenter, p);
		}
		if (currentAnchorPts_.empty()) {
			return true; // nothing to compare against (the Lua loop's anchor left): never hold on that
		}
		for (const auto& a : currentAnchorPts_) {
			const int32_t cheb = std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(p.x)),
				std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(p.y)));
			if (cheb <= WAKEZ_LANDING_RING && wakeZReachable(a, p)) {
				return true;
			}
		}
		return false;
	};
	const auto landingZRejects = [&](const Position& landing, const Position& from) -> bool {
		return zRuleWake && ivPlan.at.x == 0 && landing.x != 0 && from.x != 0 && landing.z != from.z
			&& !landingZOk(landing);
	};
	// The replacement: a free safe tile on the bot's own floor, its virtual tile first, then rings 1-5,
	// that passes the rule and (guard on) is off every screen. Unset = none.
	auto wakeZAltLanding = [&](const Position& from) -> Position {
		if (from.x == 0 || !g_game().map.getTile(from)) {
			return Position();
		}
		const bool ivCheck = ivAmbient && s_inViewGuardOn && !ivNatural && !currentAnchorPts_.empty();
		for (int r = 0; r <= 5; ++r) {
			for (int dy = -r; dy <= r; ++dy) {
				for (int dx = -r; dx <= r; ++dx) {
					if (std::max(std::abs(dx), std::abs(dy)) != r) continue; // ring r only
					const Position p(static_cast<uint16_t>(static_cast<int32_t>(from.x) + dx),
						static_cast<uint16_t>(static_cast<int32_t>(from.y) + dy), from.z);
					if (burstReservedTiles_.count(packPosU64(p))) continue;
					const auto tile = g_game().map.getTile(p);
					if (!tile) continue;
					if (const auto cs = tile->getCreatures(); cs && !cs->empty()) continue;
					if (isUnsafeWakeTile(bot, p)) continue;
					if (!landingZOk(p)) continue;
					if (ivCheck && inViewOf(p, WAKE_VISIBLE_MARGIN).stale) continue;
					burstReservedTiles_.insert(packPosU64(p));
					return p;
				}
			}
		}
		return Position();
	};
	auto logLandingReject = [&](const Position& from, const Position& landing, const char* outcome, const Position& alt) {
		botlog::debug("[WAKEZ] landing-reject path={} bot='{}' virtual=({},{},{}) landing=({},{},{}) anchor={} -> {} "
			"({},{},{}) state={} phase={} totals: reject={} alt={} hold={} kept={}",
			ivPath, bot.name, from.x, from.y, from.z, landing.x, landing.y, landing.z,
			ivBurst ? fmt::format("burst@({},{},{})", s_burstCenter.x, s_burstCenter.y, s_burstCenter.z)
			        : fmt::format("prox(n={})", currentAnchorPts_.size()),
			outcome, alt.x, alt.y, alt.z, static_cast<int>(bot.state), static_cast<int>(bot.huntPhase),
			s_wakeZLandingReject, s_wakeZLandingAlt, s_wakeZLandingHeld, s_wakeZLandingKept);
	};

	if (poolIt != hibernationPool_.end()) {
		placeAt = ivPlan.at.x != 0 ? chooseWakePosition(bot, ivPlan.at, false)
			: chooseWakePosition(bot, virtualPos.x > 0 ? virtualPos : poolIt->second->getLoginPosition(), proximityWake);
		// #315 (1): a teleport arrival lands on screen by design (with the effect); only a landing that
		// chooseWakePosition moved off the landing and its ring goes through the re-check.
		const bool ivTpLanding = ivPlan.tpArrival && placeAt.z == ivPlan.at.z && botnav::zCheb(placeAt, ivPlan.at) <= 1;
		if (ivAmbient && s_inViewGuardOn && !ivNatural && !ivTpLanding && !currentAnchorPts_.empty()
		    && inViewOf(placeAt, WAKE_VISIBLE_MARGIN).stale) {
			const Position firstLanding = placeAt;
			if (inViewReplanLanding(bot, placeAt, ivPlan, ivPre, ivCascade)) {
				s_inView60s.landingReplan++;
				botlog::debug("[INVIEW] wake landing replan path={} bot='{}' virtual=({},{},{}) landing=({},{},{}) now=({},{},{}) "
					"kind={} crossFloor={} state={} travel='{}'",
					ivPath, bot.name, virtualPos.x, virtualPos.y, virtualPos.z, firstLanding.x, firstLanding.y, firstLanding.z,
					placeAt.x, placeAt.y, placeAt.z, ivPlan.kind, ivPlan.crossFloor ? 1 : 0, static_cast<int>(bot.state),
					bot.travelPhase);
			} else if (!ivCascade) {
				// HOLD, exactly as a held in-view wake: undo what the choice reserved and rewound.
				burstReservedTiles_.erase(packPosU64(firstLanding));
				bot.huntWaypointIdx = ivIdxHunt;
				bot.advStoneRouteIdx = ivIdxAdv;
				bot.cityRouteIdx = ivIdxCity;
				const int64_t ivNow = OTSYS_TIME();
				s_inView60s.held++;
				s_inView60s.landingHeld++;
				s_inView60s.heldBots.insert(guid);
				s_inViewHoldOtherUntil[guid] = ivNow + INVIEW_HOLD_BACKOFF_MS;
				int64_t& logNext = s_inViewHoldLogNext[guid];
				if (ivNow >= logNext) {
					s_inView60s.holdStarts++;
					logNext = ivNow + 30000;
					const InViewHit lh = inViewOf(firstLanding, WAKE_VISIBLE_MARGIN);
					botlog::debug("[INVIEW] wake held path={} reason=landing bot='{}' virtual=({},{},{}) landing=({},{},{}) "
						"anchor=({},{},{}) state={} phase={} travel='{}' (re-offered in {}s)",
						ivPath, bot.name, virtualPos.x, virtualPos.y, virtualPos.z, firstLanding.x, firstLanding.y,
						firstLanding.z, lh.who.x, lh.who.y, lh.who.z, static_cast<int>(bot.state),
						static_cast<int>(bot.huntPhase), bot.travelPhase, INVIEW_HOLD_BACKOFF_MS / 1000);
				}
				return false;
			}
		}
		// #386 (#371): the floor rule on the landing. A rejected landing is undone exactly as an in-view
		// landing hold undoes it (reservation, route-index rewinds), then replaced or held.
		const Position zFrom = virtualPos.x > 0 ? virtualPos : poolIt->second->getLoginPosition();
		if (landingZRejects(placeAt, zFrom)) {
			s_wakeZLandingReject++;
			const Position rejected = placeAt;
			burstReservedTiles_.erase(packPosU64(rejected));
			bot.huntWaypointIdx = ivIdxHunt;
			bot.advStoneRouteIdx = ivIdxAdv;
			bot.cityRouteIdx = ivIdxCity;
			const Position alt = wakeZAltLanding(zFrom);
			if (alt.x != 0) {
				s_wakeZLandingAlt++;
				placeAt = alt;
				logLandingReject(zFrom, rejected, "alt", alt);
			} else {
				s_wakeZLandingHeld++;
				s_wakeZLandingHoldUntil[guid] = OTSYS_TIME() + WAKEZ_LANDING_HOLD_MS;
				logLandingReject(zFrom, rejected, "hold", Position());
				s_forceWakeGuid = 0;
				s_roamWakeGuid = 0;
				return false;
			}
		}
	}

	if (poolIt != hibernationPool_.end()) {
		player = poolIt->second;
		hibernationPool_.erase(poolIt);

		// CRITICAL: clear the isRemoved flag set by removeCreature during hibernate.
		// Creature::setRemoved() is one-way — without setNotRemoved() the woken bot
		// would be invisible to monster targeting (Spectators::find() and isTarget()
		// check isRemoved) AND filtered out of the cast viewer list (protocollogin.cpp:55
		// filters `!p->isRemoved()`). User-reported symptoms: monsters not aggroing
		// hunting bots; cast list "going on and off".
		player->setNotRemoved();

		// CRITICAL: clear the stale tile parent left over from before hibernate.
		// Game::removeCreature does NOT clear m_tile — it removes the creature from
		// the tile but the Player keeps the weak_ptr<Tile> reference. setParent with
		// an empty weak_ptr is a no-op (creature.cpp:1593 has no else-branch).
		// internalPlaceCreature line 1162 rejects creatures with non-null getParent(),
		// so without this, every pool-hit wake fell through to the slow DB-load path.
		player->clearTileParent();

		// Re-link to g_game() so monsters, spectator scans, getPlayerByName, etc. find
		// this Player again.
		g_game().addPlayer(player);
		player->setOnline(true);

		// TWO-STEP WAKE — same hook the boat NPCs and floor changes use.
		//
		// Step 1: silently place the Player at the staging tile (bot_manager.lua:22).
		// internalPlaceCreature emits NO spectator packets — that's fine here because
		// the staging tile has no real-player spectators. The Player just needs to
		// exist in the world so Step 2 can act on it.
		//
		// Step 2: internalTeleport from staging to the actual wake position. This is
		// the SAME path that Game::internalTeleport (game.cpp:2921) → Map::moveCreature
		// uses for boat NPC "yes" travel, floor-change tiles (ladders/holes/ropes),
		// and teleport tiles. It emits proper sendCreatureMove(teleport=true) to
		// spectators of the destination tile, which translates client-side to
		// sendRemoveTileThing(stagingPos) + sendAddCreature(virtualPos). The user's
		// client receives the bot through the same well-tested code path that's been
		// shipping for years for legitimate teleport events.
		//
		// Why this is safer than the previous spectator-loop approach: the loop tried
		// to mirror Game::placeCreature minus onPlacedCreature, but it iterated the
		// just-placed creature itself in the spectator set. spec->onCreatureAppear
		// with isLogin=true + spec==self routes to Player::onCreatureAppear:11433
		// which dereferences client->oldProtocol — bot Players have null client →
		// SIGSEGV. The teleport path avoids this branch entirely because it dispatches
		// to sendCreatureMove (which has a `if (client)` guard) instead of
		// onCreatureAppear.
		const Position stagingPos(31970, 32283, 7); // matches bot_manager.lua staging tile
		// chooseWakePosition validates virtualPos against unsafe-tile mask (walls, FC,
		// teleport, depot box, magic field, etc.). If unsafe, walks back through the
		// bot's route chain to find a safe prior waypoint. Falls back to town temple.
		// Prevents the "stuck inside wall" bug that occurred when virtualSim snapped
		// currentPos to a non-walkable POI tile and wake teleported the bot back to it.
		// #275: an in-view walk-in plan replaces the virtual position (already off-screen and vetted, so
		// no proximity relocation on top of it). #312: chosen (and re-checked) above, before the pool.

		// AdvStone bridge: virtual sim starts trips without setting the AdventurersGuild
		// storage (no Player object during virtualTryStartAdvStone). When the bot later
		// wakes and walks onto the aid:4253 forcefield, the MoveEvent reads storage=-1
		// and falls back to `player:getTown():getTemplePosition()` — for some bot towns
		// this returns an invalid position and the teleport silently fails, stranding
		// the bot ON the forcefield. Mirror the live startAdventurerStoneTrip path here:
		// stamp the start-town id onto the Player BEFORE the wake-teleport so the
		// MoveEvent always has a valid Town(townId).
		if (bot.advStoneActive && bot.advStoneStartTownId > 0) {
			// 52130 = Storage.Quest.U9_80.AdventurersGuild.Stone (matches the constexpr
			// declared later in this file; use literal here to avoid hoisting).
			player->addStorageValue(52130, static_cast<int32_t>(bot.advStoneStartTownId));
		}

		// Shrine bridge — same reasoning as the AdvStone bridge directly above, for the four
		// elemental shrine hubs. A bot that hibernated mid-trip and wakes at a hub never walked
		// an entrance tile, so Storage.ShrineEntrance is unset and shrine_exit.lua's fallback
		// silently fails for a bot (verified live: it stands on the flame indefinitely). Stamp
		// BEFORE the wake-teleport so the MoveEvent has valid state the moment the bot can step
		// on a flame.
		if (botNearShrineHub(placeAt)) {
			botStampShrineReturn(player, "wake");
		}

		bool placed = g_game().internalPlaceCreature(player, stagingPos, false, true);
		if (placed) {
			// Random N/S/E/W orientation so bots don't all face south by default. Set
			// BEFORE the internalTeleport below so the sendCreatureMove(teleport=true)
			// packet bakes in the new direction — spectators see the bot already facing
			// correctly on first render instead of a default-south sprite that pops to a
			// random direction one tick later. Cardinals only (no diagonals — diagonal
			// idle sprites look odd in Tibia).
			static const Direction kWakeDirs[4] = {
				DIRECTION_NORTH, DIRECTION_SOUTH, DIRECTION_EAST, DIRECTION_WEST
			};
			player->setDirection(kWakeDirs[uniform_random(0, 3)]);

			// Post-condition repair. chooseWakePosition already vets its result, but this
			// value also arrives from callers that computed it another way, and internalTeleport
			// skips queryDestination — so an FC tile here would leave the bot standing on
			// stairs. Cheap: isUnsafeWakeTile short-circuits on the common safe case.
			// #27: a sleeper logs back in on its bed. The bed tile is a house tile with a bed on it,
			// which isUnsafeWakeTile rejects by design, so the repair must not move it off.
			const bool bedWake = bedWakePlacement(bot, placeAt);
			if (!bedWake && isUnsafeWakeTile(bot, placeAt)) {
				Position repaired = safePlacementTail(bot, placeAt, burstReservedTiles_,
					/*allowWideRings=*/true, /*allowTempleFallback=*/true, "wakeBot");
				if (repaired.x > 0) {
					s_tpSafeWakeRepairs++;
					placeAt = repaired;
				}
			}

			// Teleport to the destination via the boat/floor-change hook.
			ReturnValue tpRet = BOT_TELEPORT(player, placeAt, /*pushMove=*/false);
			if (tpRet != RETURNVALUE_NOERROR) {
				// Destination unwalkable — try loginPosition, then town temple.
				tpRet = BOT_TELEPORT(player, player->getLoginPosition(), false);
				if (tpRet != RETURNVALUE_NOERROR) {
					auto town = player->getTown();
					if (town) {
						tpRet = BOT_TELEPORT(player, town->getTemplePosition(), false);
					}
				}
				if (tpRet != RETURNVALUE_NOERROR) {
					// All teleport attempts failed — bot stranded at staging. Next hibernate
					// cycle will collect it; players never see the staging tile. Log so
					// repeated strands are visible in journalctl.
					botlog::debug("[BotEngine] wakeBot: '{}' stranded at staging after teleport failures (destPos={},{},{} ret={})",
						bot.name, placeAt.x, placeAt.y, placeAt.z, static_cast<int>(tpRet));
				}
			}
		}
		if (!placed) {
			botlog::debug("[BotEngine] wakeBot: pool-hit but could not place '{}' in world; falling back to materialize", bot.name);
			// Restore the pool entry so the materialize fallback below has a chance to clean up
			hibernationPool_[guid] = player;
			player.reset();
		} else {
			g_game().addCreatureCheck(player);
			player->registerCreatureEvent("BotDeath");
			bot.playerRef = player;

			// Defensive walk-state cleanup matching hibernateBot's pool-insert path.
			// hibernateBot already clears this state on the way IN, but doing it here too
			// is a safety net — guards against future code paths that bypass the hibernate
			// cleanup (admin direct-pool-insert, race, etc). Same pattern as f71539ad7.
			if (!player->listWalkDir.empty()) {
				player->listWalkDir.clear();
				player->stopEventWalk();
			}
			player->setFollowCreature(nullptr);
			player->setAttackedCreature(nullptr);
			bot.hasWalkTarget = false;
			bot.pendingNavDest.clear();
			bot.followingCityRoute = false;
			bot.cityRouteWps.clear();
			bot.cityRouteIdx = 0;
			bot.hasFleeTarget = false;
			bot.fleeDirectional = false;

			botlog::debug("[BotEngine] wakeBot: pool-hit '{}' at ({},{},{}) — no DB load (pool size={})",
				bot.name, placeAt.x, placeAt.y, placeAt.z, hibernationPool_.size());
		}
	}

	// Slow path: pool empty (e.g. server restart cleared the pool, or admin hibernate
	// before the pool existed). Materialize from DB as before.
	if (!player) {
		jitter_t.cause = "db_load";
		player = materializePlayerFromDb(bot);
		if (!player) {
			botlog::debug("[BotEngine] wakeBot: failed to materialize '{}'; staying hibernated", bot.name);
			return false;
		}
		// AdvStone bridge (same as pool-hit path above): bridge the missing storage so
		// the forcefield MoveEvent teleports to a valid town.
		if (bot.advStoneActive && bot.advStoneStartTownId > 0) {
			// 52130 = Storage.Quest.U9_80.AdventurersGuild.Stone (matches the constexpr
			// declared later in this file; use literal here to avoid hoisting).
			player->addStorageValue(52130, static_cast<int32_t>(bot.advStoneStartTownId));
		}
		// Materialize places at loginPosition; resync to a safe wake position if it differs.
		// chooseWakePosition validates the destination and walks back through the route
		// chain if virtualPos lands on a non-walkable POI tile.
		Position safePos = ivPlan.at.x != 0 ? chooseWakePosition(bot, ivPlan.at, false)
			: chooseWakePosition(bot, virtualPos.x > 0 ? virtualPos : player->getPosition(), proximityWake);
		// #386 (#371): the floor rule on this landing too. The Player is already materialised here, so there
		// is no hold: a rejected landing is replaced when a tile on the bot's own floor passes, else kept.
		if (const Position zFrom = virtualPos.x > 0 ? virtualPos : player->getPosition(); landingZRejects(safePos, zFrom)) {
			s_wakeZLandingReject++;
			const Position alt = wakeZAltLanding(zFrom);
			if (alt.x != 0) {
				s_wakeZLandingAlt++;
				burstReservedTiles_.erase(packPosU64(safePos));
				bot.huntWaypointIdx = ivIdxHunt;
				bot.advStoneRouteIdx = ivIdxAdv;
				bot.cityRouteIdx = ivIdxCity;
				logLandingReject(zFrom, safePos, "alt", alt);
				safePos = alt;
			} else {
				s_wakeZLandingKept++;
				logLandingReject(zFrom, safePos, "kept", Position());
			}
		}
		// Shrine bridge (same as the pool-hit path above). Placed AFTER safePos because that —
		// not virtualPos — is where the bot will physically stand.
		if (botNearShrineHub(safePos)) {
			botStampShrineReturn(player, "wake-db");
		}
		// Random N/S/E/W orientation BEFORE the resync teleport so the move packet bakes
		// the direction. Same rationale as the pool-hit path above.
		static const Direction kWakeDirs[4] = {
			DIRECTION_NORTH, DIRECTION_SOUTH, DIRECTION_EAST, DIRECTION_WEST
		};
		player->setDirection(kWakeDirs[uniform_random(0, 3)]);
		if (player->getPosition() != safePos && safePos.x > 0) {
			botlog::debug("[BotEngine] wakeBot: syncing '{}' from DB pos ({},{},{}) to safe pos ({},{},{})",
				bot.name,
				player->getPosition().x, player->getPosition().y, player->getPosition().z,
				safePos.x, safePos.y, safePos.z);
			BOT_TELEPORT(player, safePos, true);
		}

		// Future-proof: materializePlayerFromDb creates a fresh Player so listWalkDir is
		// naturally empty, but apply the same cleanup defensively in case that function
		// or internalTeleport ever leaves residual state. Same pattern as f71539ad7.
		if (!player->listWalkDir.empty()) {
			player->listWalkDir.clear();
			player->stopEventWalk();
		}
		player->setFollowCreature(nullptr);
		player->setAttackedCreature(nullptr);
		bot.hasWalkTarget = false;
		bot.pendingNavDest.clear();
		bot.followingCityRoute = false;
		bot.cityRouteWps.clear();
		bot.cityRouteIdx = 0;
		bot.hasFleeTarget = false;
		bot.fleeDirectional = false;
	}

	// #229: whatever route this bot starts next resumes where it can walk to (startCityRoute).
	s_routeResumeAfterWake[bot.guid] = OTSYS_TIME();

	// Resume floor-change from a clean state if it was stuck.
	if (bot.fcState == FloorChangeState::STEPPING_ON) {
		bot.fcState = FloorChangeState::SCANNING;
	}

	// Travel-state wake fix: the static maps s_travelStartTime / s_routeProgress are
	// process-scoped and survive hibernation. If a bot was hibernated mid-travel for
	// longer than TRAVEL_TIMEOUT_MS (5 min), the first doTraveling tick after wake
	// would see a pre-expired timer and fire the global timeout immediately —
	// teleporting the bot to temple + IDLE without giving it a chance to resume travel.
	// Reset both timers so the woken bot gets a fresh 5-min window from THIS tick.
	if (bot.state == BotAIState::TRAVELING) {
		s_travelStartTime[bot.guid] = OTSYS_TIME();
		s_routeProgress.erase(bot.guid);
	}

	// Parallel fix for HUNTING TRAVEL_TO phase: s_huntTravelStart is a process-scoped static
	// map that survives hibernation. When virtual sim runs for >HUNT_TRAVEL_MAX_MS (5 min) and
	// the bot then wakes, the live AI's TRAVEL_TO handler reads the stale timer, sees it as
	// pre-expired, and fires the global timeout immediately — teleporting bot to spawn-or-temple
	// and stalling mid-route until re-hibernation. Empirically reproduced 2026-05-16 with
	// Ophelia Frostborn on City Walk Venore→Thais (id=1308), 10 min hibernation → 28s stuck at
	// wake position (32512,32092,7) until re-hibernation at same tile. Same signature as Isolde
	// Stoneguard's 95s-stuck case. Reset the timer to give the woken bot a fresh 5-min window.
	if (bot.state == BotAIState::HUNTING && bot.huntPhase == HuntPhase::TRAVEL_TO) {
		s_huntTravelStart[bot.guid] = OTSYS_TIME();
	}
	// #240: the same for PREPARING. prepareStartTime is the virtual one (the virtual prep budget is
	// twice the live one), so a bot woken late in its virtual prep hit doHuntPrepare's 5-min timeout
	// on its FIRST live tick and skipped straight to TRAVEL_TO -- the party in #240 left its depot
	// 0 s after the wake. And the walk legs (step 0 depot, step 2 shop) lose their city route above
	// while the virtual sim left prepareHasTarget=true without ever setting prepareTarget, so the
	// live step walked to a stale target until 150 path failures skipped it. Re-plan the leg instead
	// (startCityRoute resumes from where the bot can walk to, #229).
	if (bot.state == BotAIState::HUNTING && bot.huntPhase == HuntPhase::PREPARING) {
		bot.prepareStartTime = OTSYS_TIME();
	}
	if (bot.state == BotAIState::HUNTING
	    && (bot.huntPhase == HuntPhase::PREPARING || bot.huntPhase == HuntPhase::RESUPPLYING)
	    && (bot.prepareStep == 0 || bot.prepareStep == 2)) {
		bot.prepareHasTarget = false;
	}

	setBotHibernated(bot, false);
	bot.active = true;
	creditWakeMana(bot, player); // #187: plausible mana for the time away, not a refill to 100 %

	// BOT_LIVENESS_PACK: refresh the idle litter-drop budget so each awake session gets
	// one fresh drop opportunity (the once-per-wake cap resets on un-hibernate).
	bot.fidgetStationarySince = 0;
	bot.fidgetRolledThisStop  = false;
	bot.fidgetDroppedThisWake = false;

	// Mount roll for the woken bot. Placed after both the pool-hit and the DB-materialize
	// branches have converged, so `player` is live and placed either way. This is the
	// dominant reconnect path in steady state — activateBot alone left woken bots with
	// whatever mount state they happened to carry into hibernation. Self-throttled against
	// proximity-wake churn, so a bot oscillating near an observer keeps its current look.
	rollMountForReconnect(bot, player);

	// Player spawn-claim defense-in-depth (NB1): wakeBot resumes a HUNTING bot from its
	// preserved state without passing through any assignment gate. In a consistent state the
	// kick already aborted this bot (huntScriptId zeroed), so this never fires — but guard
	// against invariant drift so a woken bot can never silently resume a player-claimed hunt.
	if (bot.huntScriptId > 0) {
		std::string sg;
		for (const auto& s : huntScripts_) {
			if (s.id == bot.huntScriptId) { sg = s.spawnGroup; break; }
		}
		if (isScriptPlayerClaimed(bot.huntScriptId, sg)) {
			activeHunts_.erase(bot.huntScriptId);
			if (!sg.empty()) activeSpawnGroups_.erase(sg);
			bot.huntScriptId = 0;
			bot.state = BotAIState::IDLE;
			castLog(bot, "WAKE: hunt script player-claimed, resetting to IDLE");
		}
	}

	// #27: up from the bed (stock wakeUp: regeneration, sleeper cleared, bed sprite reset).
	finishBedWake(bot, player, proximityWake ? "wake_prox" : "wake");

	bot.currentPos = player->getPosition();
	bot.lastPos = bot.currentPos;
	// #284: a save before the next saveAll (a market deal) writes loginPosition, which still named the
	// tile this bot hibernated on -- older than the position the flush had put in the row.
	player->loginPosition = bot.currentPos;
	syncBotLevel(bot, *player, "wake"); // refresh on wake (#346: logs a change)
	// Don't reset tickCounter — preserves heal cadence alignment

	// BOT_LIVENESS (2026-06-13): login sparkle for proximity wakes that landed ON a
	// viewer's screen. chooseWakePosition already relocated qualifying route-following
	// bots OFF-screen (they walk in → no sparkle); the bots still on-screen here are
	// idle/dwelling/city bots with no hibernation-surviving route — emit a teleport
	// sparkle so they read as a login instead of a silent pop-in. wouldBeSeenByAnchor(.,0)
	// is false for a bot stranded at the remote staging tile (no anchor there), so a
	// failed-teleport bot never sparkles. Off-screen + teleport/explicit wakes: no sparkle.
	// addMagicEffect sends to spectators (incl. cast viewers) and is a no-op if unobserved.
	const bool wokeVisible = wouldBeSeenByAnchor(bot.currentPos, 0);
	// #275: classify every in-view materialisation (both switch arms, so the A/B compares like with
	// like) and start the walk-in of a relocated IDLE/DWELLING bot.
	const InViewHit ivLand = wokeVisible ? inViewOf(bot.currentPos, 0) : InViewHit {};
	const bool ivBoatArrival = ivNatural || (bot.state == BotAIState::TRAVELING && bot.travelPhase == "teleported");
	// #315 (1): materialised on (or beside) the teleport landing it was planned on: an arrival.
	const bool ivTpArrived = ivPlan.tpArrival && bot.currentPos.z == ivPlan.at.z && botnav::zCheb(bot.currentPos, ivPlan.at) <= 1;
	if (ivLand.any) {
		if (!ivLand.stale) {
			s_inView60s.fresh++;
		} else if (ivBoatArrival) {
			s_inView60s.boat++;
		} else if (ivTpArrived) {
			// counted (tpArrive) and logged with the walk-in below
		} else if (!ivAmbient && !(ivCascade && (proximityWake || ivBurst))) {
			s_inView60s.popinExplicit++;
		} else {
			s_inView60s.popin++;
			botlog::debug("[INVIEW] wake popin path={} guard={} bot='{}' at=({},{},{}) virtual=({},{},{}) anchor=({},{},{}) "
				"state={} phase={} travel='{}' plan={}",
				ivPath, s_inViewGuardOn ? "on" : "off", bot.name, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
				virtualPos.x, virtualPos.y, virtualPos.z, ivLand.who.x, ivLand.who.y, ivLand.who.z,
				static_cast<int>(bot.state), static_cast<int>(bot.huntPhase), bot.travelPhase, ivPlan.kind);
		}
	}
	if (ivPlan.at.x != 0) {
		const bool stage = std::string_view(ivPlan.kind) == "stage";
		const bool travelWalk = std::string_view(ivPlan.kind) == "travel";
		const bool phaseWalk = std::string_view(ivPlan.kind) == "phase";
		// #315 (4): the REAL-wake counts. A teleport arrival is a staging search that found no off-screen
		// tile, so it counts as a fail there and as tparrive itself.
		if (ivPlan.searched) {
			if (ivPlan.tpArrival) {
				s_inView60s.stageFails++;
			} else {
				s_inView60s.stageSearches++;
				if (ivPlan.crossFloor) s_inView60s.stageZ++;
			}
		}
		if (ivPartyOwn) s_inView60s.partyOwn++;
		if (ivPlan.tpArrival) {
			s_inView60s.tpArrive++;
			s_inViewTpArriveNext[packPosU64(ivPlan.tpLanding)] = OTSYS_TIME()
				+ uniform_random(INVIEW_TPARRIVE_GAP_MIN_MS, INVIEW_TPARRIVE_GAP_MAX_MS);
			botlog::debug("[INVIEW] wake tparrive via={} path={} bot='{}' kind={} landing=({},{},{}) at=({},{},{}) target=({},{},{}) "
				"seen={} state={} huntPhase={} travel='{}' adv={}",
				ivPlan.tpVia, ivPath, bot.name, ivPlan.kind, ivPlan.tpLanding.x, ivPlan.tpLanding.y, ivPlan.tpLanding.z,
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, virtualPos.x, virtualPos.y, virtualPos.z,
				ivLand.stale ? 1 : 0, static_cast<int>(bot.state), static_cast<int>(bot.huntPhase), bot.travelPhase,
				bot.advStoneActive ? 1 : 0);
			if (bot.advStoneActive && std::string_view(ivPlan.kind) == "tparrive-adv") {
				// The trip begins again where every trip begins, on the stone's landing: phase 0 walks the
				// route from the entry, dwells at its idle waypoint (a fresh dwell: this is a new visit as
				// far as anyone watching can tell), then leaves by the forcefield. A new trip budget too,
				// or an old trip's deadline would send it home the moment it arrived.
				stopAdvStoneTrainingIfActive(bot);
				bot.advStonePhase = 0;
				bot.advStoneRouteIdx = 0;
				bot.advStoneDwellUntil = 0;
				bot.advStoneDeadline = 0;
				armAdvStoneTripDeadline(bot.guid);
			}
		}
		if (ivCascade) s_inView60s.walkinCascade++;
		else if (ivPlan.tpArrival) { /* tpArrive above */ }
		else if (stage) s_inView60s.walkinStage++;
		else if (travelWalk) s_inView60s.walkinTravel++;
		else if (phaseWalk) s_inView60s.walkinPhase++;
		else s_inView60s.walkinRoute++;
		// IDLE and DWELLING bots have nothing of their own that walks them back into view (the wake
		// cleared any POI walk), so give them the walk back to where they were. Hunting, travelling
		// and party bots follow their own route / leader from the new tile.
		const bool walkBack = !ivCascade && (bot.state == BotAIState::IDLE || bot.state == BotAIState::DWELLING)
			&& !bot.advStoneActive;
		if (walkBack) beginInViewWalkIn(bot, ivPre);
		// #287: a TRAVELING bot keeps its state and phase; doTraveling walks it back to where it woke
		// before the phase machine resumes (tickInViewPhaseWalkIn).
		if (travelWalk && bot.state == BotAIState::TRAVELING) {
			InViewWalkIn tw;
			tw.target = ivPre.target;
			tw.sinceMs = OTSYS_TIME();
			tw.travel = true;
			tw.travelPhase = bot.travelPhase;
			tw.stagedAt = bot.currentPos;
			bot.pathFailCount = 0;
			s_inViewWalkIn[bot.guid] = std::move(tw);
		}
		// #312 (2): a HUNTING bot keeps its phase the same way; doHunting walks it back first.
		if (phaseWalk && bot.state == BotAIState::HUNTING) {
			InViewWalkIn hw;
			hw.target = ivPre.target;
			hw.sinceMs = OTSYS_TIME();
			hw.travel = true;
			hw.hunt = true;
			hw.huntPhase = bot.huntPhase;
			hw.stagedAt = bot.currentPos;
			bot.pathFailCount = 0;
			s_inViewWalkIn[bot.guid] = std::move(hw);
		}
		botlog::debug("[INVIEW] wake walkin kind={} path={} bot='{}' travel='{}' huntPhase={} from=({},{},{}) to=({},{},{}) dist={} "
			"crossFloor={} walkBack={}",
			ivPlan.kind, ivPath, bot.name, bot.travelPhase, static_cast<int>(bot.huntPhase), virtualPos.x, virtualPos.y,
			virtualPos.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
			std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(virtualPos.x)),
				std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(virtualPos.y))),
			ivPlan.crossFloor ? 1 : 0,
			walkBack ? (ivPre.wasDwelling ? "dwell" : (ivPre.hadWalk ? "carry-on" : "idle"))
				: (travelWalk ? "travel" : (phaseWalk ? "phase" : (ivPartyOwn ? "party-own" : "own-route"))));
	}
	if (!s_inViewGuardOn) {
		if (proximityWake && wokeVisible) {
			g_game().addMagicEffect(bot.currentPos, CONST_ME_TELEPORT);
		}
	} else if (ivLand.stale && (proximityWake || ivBurst || ivBoatArrival || ivTpArrived)) {
		// A fresh anchor's own map load needs no effect; a boat arrival and any residual pop-in do.
		g_game().addMagicEffect(bot.currentPos, CONST_ME_TELEPORT);
	}

	// Stagger AI burst: 2026-05-27 redesigned from counter+cap (which only spread the
	// first 10 bots before clamping) to GUID-based deterministic stagger, matching
	// Gesior's per-bot stagger pattern. With 200 bots waking in proximity, the old
	// scheme had bots 11-200 all clamping to the same 13-tick quiet period — they
	// all ran their first AI burst on the same dispatcher window ~2.6s later,
	// producing the 5s GAP_SLOW cascades observed at 12:00:47.
	//
	// New: each bot picks its own deterministic stagger from its guid, spreading
	// the first-AI burst across (WAKE_STAGGER_SPREAD_TICKS × engine tick interval).
	// At 200ms tick × 30 ticks = 6s spread, average ~3s. Multiplying guid by 7 (a
	// small prime) decorrelates adjacent guids so neighbouring bots in the array
	// don't share modulo positions.
	// BOT_LIVENESS (2026-06-13): proximity wakes (walk-by / cast-watch, ≤5/300ms) use the
	// short quiet window so bots near a viewer act in ~200-800ms. TELEPORT/EXPLICIT mass
	// wakes keep the full GUID stagger (anti-cascade). Both keep a guid-decorrelated spread.
	// Third case (2026-08-21): a TELEPORT-burst bot standing inside the arriving player's
	// viewport. It has already been placed in the world by the code above, so the player sees it
	// immediately -- the only thing the long stagger buys here is that they watch it stand
	// motionless for up to 3.2s. Give those the short window; everything else is unchanged.
	//
	// Gated on s_burstCenterValid, which is set only for the duration of wakeBotsInRadius, so the
	// 300ms Lua proximity monitor, /cavebot wake and cast-login wakes all keep their old paths.
	const bool visibleBurstWake = !proximityWake && s_burstCenterValid
		&& botVisibleFrom(s_burstCenter, bot.currentPos);
	if (visibleBurstWake) {
		bot.wakeQuietTicks = WAKE_QUIET_VISIBLE_BASE_TICKS
			+ static_cast<uint8_t>((guid * 7u) % WAKE_QUIET_VISIBLE_SPREAD_TICKS);
	} else if (proximityWake) {
		bot.wakeQuietTicks = WAKE_QUIET_PROX_BASE_TICKS + static_cast<uint8_t>((guid * 7u) % WAKE_QUIET_PROX_SPREAD_TICKS);
	} else {
		bot.wakeQuietTicks = WAKE_QUIET_BASE_TICKS + static_cast<uint8_t>((guid * 7u) % WAKE_STAGGER_SPREAD_TICKS);
	}
	if (visibleBurstWake) {
		// Confirms from journalctl which bots actually took the fast tier -- the acceptance check
		// is "did the statues stop", and this is how that is verified without guessing.
		botlog::debug("[WAKE_FAST] bot='{}' guid={} at=({},{},{}) eye=({},{},{}) quiet={}",
			bot.name, guid, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
			s_burstCenter.x, s_burstCenter.y, s_burstCenter.z, bot.wakeQuietTicks);
	}
	if (recentWakeStagger_ < WAKE_STAGGER_CAP) {
		recentWakeStagger_++; // kept for legacy diagnostic / non-burst single-wake paths
	}

	// Re-enable cast broadcasting (hibernateBot switched it off).
	enableBotCastBroadcast(guid, player);
	botGuildOnlineSync(player, "wake"); // #435: hibernate took it off its guild's online list

	// #492: woken inside a virtual house visit -- give the body the activity the visit rolled
	// (dummy training, lying down in the bed, facing the hireling/shrine). The in-view guard above
	// already held any ambient wake whose house tile is on a viewer's screen.
	if (isVirtualHouseRun(guid)) {
		vhouse5m_.wakes++;
		applyHouseBodyActivity(bot, player, proximityWake ? "wake_prox" : "wake");
	}

	// [WAKE_VIS] closed-loop telemetry: path=prox (walk-by/cast, off-screen+sparkle
	// eligible) vs burst (teleport/explicit, unchanged); visible=did it land on a
	// viewer's screen (true ⇒ sparkled; false on a proximity wake ⇒ walked in off-screen
	// or genuinely off-screen); anchors=current anchor count. Lets journalctl confirm the
	// fix (proximity wakes near a viewer should be mostly visible=false or visible=true+spark).
	// #71 acceptance: an ambient (idle/dwelling) wake, roam injections counted as ROAM_STAGE by injectRoamBot.
	if (s_roamWakeGuid != guid && ambientCityRuleApplies(bot)) cityAudit(PlacePath::WAKE, bot.currentPos);
	botlog::debug("[BotEngine] Woke bot '{}' at ({},{},{}) state={} huntPhase={} [WAKE_VIS path={} visible={} sparkle={} anchors={}]",
		bot.name, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
		static_cast<int>(bot.state), static_cast<int>(bot.huntPhase),
		proximityWake ? "prox" : "burst", wokeVisible ? 1 : 0,
		(proximityWake && wokeVisible) ? 1 : 0, currentAnchorPts_.size());

	// BOT_TEST_HARNESS: structured twin of the [WAKE_VIS] line for WATCHED bots. `path` splits
	// the log's "burst" into burst (teleport fan-out, wakeBotsInRadius) and explicit (/cavebot wake,
	// cast login, cascade). `landing` is where the virtual sim had the bot; `moved` is how far the
	// wake placement (chooseWakePosition: off-screen staging / unsafe-tile walk-back) moved it.
	if (audFor(AUD_WAKE, guid)) [[unlikely]] {
		botAudBegin("wake", &bot);
		botAudStr("result", "ok");
		botAudStr("path", proximityWake ? "prox" : (s_burstCenterValid ? "burst" : "explicit"));
		botAudInt("visible", wokeVisible ? 1 : 0);
		botAudInt("sparkle", (proximityWake && wokeVisible) ? 1 : 0);
		botAudInt("fast", visibleBurstWake ? 1 : 0);
		botAudPos("landing", virtualPos);
		botAudInt("moved", std::max({ std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(virtualPos.x)),
		                              std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(virtualPos.y)),
		                              std::abs(static_cast<int32_t>(bot.currentPos.z) - static_cast<int32_t>(virtualPos.z)) }));
		botAudInt("quietTicks", bot.wakeQuietTicks);
		botAudInt("anchors", static_cast<int64_t>(currentAnchorPts_.size()));
		botAudInt("cascade", s_inPartyCascade ? 1 : 0);
		botAudEnd();
		// #125: was audNamed (named watches only), so `watch *` runs never saw first_act. Wakes are
		// ~1/s server-wide; the tick loop pays a lookup only while one is pending.
		if (audFor(AUD_WAKE, guid)) {
			auto& ab = s_audBot[guid];
			if (ab.wakeAtMs == 0) s_audFirstActPending++;
			ab.wakeAtMs = botAudEpochMs(); // closed by the first AI tick (event=first_act)
		}
	}

	// Cascade: any party member woken → wake the whole team and materialize the Canary
	// Party retroactively. The thread_local guard ensures Party::create runs once at the
	// outermost call (cascade initiator), AFTER all members are live regardless of who
	// triggered the wake (leader or support). File-scope (see s_inPartyCascade above)
	// so shouldGateWake can also read it and exempt cascade members from the density cap.
	// #261 strict test scope: no party co-wake at all, so the woken bot comes up alone. The WHOLE
	// block is skipped, not just the member wakes: materializeCanaryParty would otherwise build a
	// leader-only Canary party, and its early return on "leader already leads a party" would then
	// keep the supports out of it once they wake later. See s_wakeProxStrict for what each side does.
	bool strictNoCascade = false;
	if (!s_inPartyCascade && !s_wakeProximityOn && s_wakeProxStrict) [[unlikely]] {
		if (s_botToPartyHunt.count(guid)) {
			strictNoCascade = true;
			s_wakeProx60s.strictCascade++;
			botlog::debug("[WAKEPROX] strict: '{}' woke without its party #{} (cascade suppressed)",
				bot.name, s_botToPartyHunt[guid]);
		}
	}
	if (!s_inPartyCascade && !strictNoCascade) {
		auto phIt = s_botToPartyHunt.find(guid);
		if (phIt != s_botToPartyHunt.end()) {
			uint32_t partyHuntId = phIt->second;

			// Phase B.1 fix (2026-06-01): RAII guard on s_inPartyCascade. The prior bare
			// set-true/set-false pattern would leak `true` permanently for this dispatcher
			// thread if any of the recursive wakeBot calls or materializeCanaryParty threw
			// — and once leaked, every subsequent wake bypasses shouldGateWake's density
			// cap silently until server restart. RAII makes the unwind safe.
			struct CascadeGuard {
				CascadeGuard() { s_inPartyCascade = true; }
				~CascadeGuard() { s_inPartyCascade = false; }
			} _cascadeGuard;

			// Snapshot member guids (s_partyHuntMembers may be mutated by recursive wakes).
			std::vector<uint32_t> members;
			auto memberIt = s_partyHuntMembers.find(partyHuntId);
			if (memberIt != s_partyHuntMembers.end()) {
				members = memberIt->second;
			}

			// Wake every OTHER hibernated member (recursive — inPartyCascade prevents nested cascade).
			for (uint32_t memberGuid : members) {
				if (memberGuid == guid) continue;
				auto it = guidToIndex_.find(memberGuid);
				if (it == guidToIndex_.end()) continue;
				if (bots_[it->second].hibernated) {
					// Propagate the initiating wake's path to cascade members so a
					// teleport-burst party stays "burst" (no sparkle storm) and a
					// proximity party walks in / sparkles consistently.
					s_proximityWake = proximityWake;
					wakeBot(memberGuid);
				}
			}

			// All members live now — build the real Canary Party.
			materializeCanaryParty(partyHuntId);
			// CascadeGuard destructor resets s_inPartyCascade=false on scope exit.
		}
	}
	wakeGranted60s_++;
	s_densityBackoff.erase(guid);
	if (!s_wakeProxSettle.empty()) s_wakeProxSettle.erase(guid);
	return true;
}

std::vector<uint32_t> BotEngine::getHibernatedBotGuids() const {
	std::vector<uint32_t> out;
	out.reserve(bots_.size());
	for (const auto &bot : bots_) {
		if (bot.hibernated) out.push_back(bot.guid);
	}
	return out;
}

uint32_t BotEngine::getHibernatedBotGuidByName(const std::string &name) const {
	for (const auto &bot : bots_) {
		if (bot.hibernated && bot.name == name) {
			// CONTRACT: this getter has exactly one caller — botCameraLogin
			// (protocolgame.cpp), which immediately follows up with wakeBot(guid).
			// Arm the single-shot density-gate bypass here so that explicit
			// by-name cast wake succeeds even when the bot sits in the
			// outerLimitPct=0 no-wake band. The flag is consumed by the very
			// next shouldGateWake call (any guid), so it cannot leak. If this
			// getter ever gains a second caller that does NOT wake, revisit.
			s_forceWakeGuid = bot.guid;
			return bot.guid;
		}
	}
	return 0;
}

uint32_t BotEngine::hibernateAllEligibleBots() {
	// Snapshot guids first; cascade calls may mutate iteration order.
	// Owner report 2026-11-25: never hibernate a bot someone is looking at -- it vanishes from their
	// screen. A bot on any anchor's screen (a real player, or a cast-watched bot = its viewer) and a
	// cast-watched bot itself are skipped. The harness preamble runs before its own clients log in,
	// so every anchor it sees then belongs to someone outside the test.
	refreshAnchorsIfStale(0);
	std::vector<uint32_t> guids;
	guids.reserve(bots_.size());
	uint32_t skipped = 0;
	uint32_t skippedPinned = 0;
	for (const auto &bot : bots_) {
		if (!bot.active || bot.hibernated) continue;
		// #276: hibernateall is a mass operation and never takes a pinned bot -- a test that pins its
		// subjects and then clears the floor keeps them. `/cavebot <bot> hibernate` still works.
		if (s_debugPinned.count(bot.guid) > 0) {
			skippedPinned++;
			continue;
		}
		const auto p = bot.getPlayer();
		if ((p && p->getCastViewerCount() > 0) || wouldBeSeenByAnchor(bot.currentPos, WAKE_VISIBLE_MARGIN)) {
			skipped++;
			continue;
		}
		guids.push_back(bot.guid);
	}
	uint32_t count = 0;
	for (uint32_t guid : guids) {
		s_hibernatePath = "hibernateall"; // #275: already skips visible bots above
		if (hibernateBot(guid)) ++count;
	}
	s_hibAllSkippedVisible = skipped;
	s_hibAllSkippedPinned = skippedPinned;
	botlog::debug("[PROBE] hibernateall hibernated {} bot(s), skipped {} visible, {} pinned (anchors={})", count,
		skipped, skippedPinned, currentAnchorPts_.size());
	return count;
}

uint32_t BotEngine::wakeAllHibernatedBots() {
	// Mass-wake (admin/debug). Same burst semantics as wakeBotsInRadius so all 200 bots
	// don't pile on identical virtualPos tiles when they wake simultaneously.
	beginWakeBurst();
	std::vector<uint32_t> guids;
	guids.reserve(bots_.size());
	for (const auto &bot : bots_) {
		if (bot.hibernated) guids.push_back(bot.guid);
	}
	uint32_t count = 0;
	for (uint32_t guid : guids) {
		// Explicit admin/benchmark bulk wake: bypass the density gate per-guid.
		// Without this, outerLimitPct=0 band mode reduces wake_all to "wake only
		// bots within midRadius of an anchor" — silently invalidating before/after
		// CPU benchmark runs that rely on hibernate_all/wake_all symmetry.
		s_forceWakeGuid = guid;
		s_proximityWake = false;  // EXPLICIT admin/benchmark bulk wake — no off-screen/sparkle
		if (wakeBot(guid)) ++count;
	}
	return count;
}

// Phase B file-scope statics are declared higher up (~line 1175) so they precede
// wakeBot, which reads s_inPartyCascade. See "PERF_INVESTIGATION_2026-05-24 Phase B"
// block there.

void BotEngine::refreshAnchorsIfStale(int64_t maxAgeMs) {
	const int64_t now = OTSYS_TIME();
	if (anchorsRefreshedAt_ != 0 && (now - anchorsRefreshedAt_) < maxAgeMs) {
		// Cache is fresh enough — reuse current clusters + counters.
		return;
	}

	const int32_t clusterRadius = static_cast<int32_t>(g_configManager().getNumber(BOT_DENSITY_ANCHOR_CLUSTER_RADIUS));
	const int32_t innerRadius   = static_cast<int32_t>(g_configManager().getNumber(BOT_DENSITY_CAP_INNER_RADIUS));
	const int32_t midRadius     = static_cast<int32_t>(g_configManager().getNumber(BOT_DENSITY_CAP_MID_RADIUS));
	const int32_t outerRadius   = static_cast<int32_t>(g_configManager().getNumber(BOT_DENSITY_CAP_OUTER_RADIUS));

	// Snapshot previous-cluster centroids so we can log [DENSITY] cluster_dissolve for
	// any cluster that vanishes this refresh. Same packed-centroid key as the rate-limiter.
	std::vector<AnchorCluster> prevAnchors = std::move(currentAnchors_);
	currentAnchors_.clear();

	// Build anchor position list (real players + cast-watched bot players). Mirrors the
	// filter in bot_hibernation.lua lines 84-88. Z-agnostic Chebyshev for all rings.
	// Cleared HERE, not alongside the two lists further down, because unlike them it is filled
	// DURING the player loop rather than after it. Clearing it down there wiped it immediately
	// after it was populated — every refresh — so isScriptHuntRepelled hit its empty early-out at
	// all six gate sites and the entire repel did nothing. Caught in review; this codebase has now
	// produced a fix that compiled, deployed and was inert three separate times.
	huntRepelPts_.clear();

	struct AnchorPos { Position p; bool roamOk; bool keepout; uint32_t id = 0; bool cam = false; };
	std::vector<AnchorPos> anchors;
	anchors.reserve(8);
	// #32: why each anchor is not a roam anchor right now (gauge) + transitions for the log.
	std::memset(anchorRefusedNow_, 0, sizeof(anchorRefusedNow_));
	std::unordered_map<uint32_t, uint8_t> anchorWhyNow;
	auto guardAnchor = [&](uint32_t id, const Position& pos, bool& roamOk, bool& keepout) {
		const PlaceWhy w = roamAnchorRefusal(id, pos);
		if (w == PlaceWhy::NONE) return;
		anchorRefusedNow_[static_cast<size_t>(w)]++;
		// A boss room / no-logout tile / tp room needs no geometry: placementRefusal keeps every roamer
		// out of those tiles. A dense spawn does: the existing keep-out keeps roamers 30 tiles off it
		// and retires any already inside -- the same treatment a claimed hunt gets.
		if (w == PlaceWhy::DENSE) keepout = true;
		if (!roamOk) return; // already ineligible for its own reason (a hunt): not the guard's refusal
		roamOk = false;
		anchorWhyNow[id] = static_cast<uint8_t>(w);
		auto prev = anchorLastWhy_.find(id);
		if (prev == anchorLastWhy_.end() || prev->second != static_cast<uint8_t>(w)) {
			placeGuardCount(PlacePath::ROAM_ANCHOR, w);
			botlog::debug("[BotEngine] [ROAM] anchor_refused id={} why={} at=({},{},{})", id, placeWhyName(w), pos.x, pos.y, pos.z);
		}
	};
	for (const auto& [id, player] : g_game().getPlayers()) {
		if (!player) continue;
		const bool isBot = player->isBotPlayer();
		if (isBot && player->getCastViewerCount() == 0) continue;  // bot without cast viewer → not an anchor

		// BOT_AMBIENT_ROAM suppression. An anchor can be a perfectly good camera and still be
		// somewhere we must not send wanderers: nobody mid-hunt wants ambient strangers arriving in
		// the spawn they are working. The anchor still counts for visibility and for the density
		// cap — only roam's own targeting skips it.
		bool roamOk = true;
		bool keepout = false;   // roamOk is about who an injection is RAISED FOR; this is about
		                        // where any roamer may stand. See roamSuppressedPts_.
		if (isBot) {
			// A cast-watched bot actually working its spawn: PATROLLING is the phase where the bot
			// is in among the monsters, and the only one that suppresses.
			//
			// Known and accepted gap, recorded because the comment that used to sit here got it
			// wrong: LEAVING is NOT a road phase at its start. It begins at the patrol terminus,
			// inside the spawn (bot_hunt.cpp, the "hunt ended" branch that logs pos=), and abortHunt
			// enters it mid-patrol; it may last LEAVING_PHASE_MAX_MS = 5 minutes. A bot on its way
			// out is deliberately left as ordinary company — the operator's call, 2026-08-24 — but
			// nobody should re-derive "LEAVING means the road" from this comment.
			//
			// The predicate is isBotSpawnEngaged, not an inline phase test, because a party-hunt
			// MEMBER has no hunt phase of its own — see that function for the whole story.
			if (auto bit = guidToIndex_.find(player->getGUID()); bit != guidToIndex_.end()) {
				const HuntScript* worked = nullptr;
				if (isBotSpawnEngaged(bots_[bit->second], &worked)) {
					roamOk = false;
					// Geometry, unlike targeting, is reserved for actual spawns: a quest patrols
					// with the same phase but walks an authored route through towns and roads, and
					// a 30-tile no-roam bubble dragged across a city is a bigger cost than the
					// company it saves the quest bot.
					keepout = !botScriptIsQuest(worked);
				}
			}
		} else if (isPlayerHuntEngaged(player->getGUID()) && !isInTownArea(player->getPosition())) {
			roamOk = false;
			keepout = true;   // a claimed spawn, and the claimant said so explicitly
			// Same test, second consumer: this player also repels HUNT ASSIGNMENT (see
			// isScriptHuntRepelled). Recorded here because the condition is already computed and
			// caching it per refresh is what keeps the selector's cost flat.
			huntRepelPts_.push_back(player->getPosition());
			huntRepelPtsPeak_ = std::max(huntRepelPtsPeak_, static_cast<uint32_t>(huntRepelPts_.size()));
		}
		guardAnchor(player->getID(), player->getPosition(), roamOk, keepout);
		if (roamOk && !residents_.empty()) {
			// On a starter island the residents are the company; nobody travels there from the mainland.
			const Position& at = player->getPosition();
			botresident::Island island {};
			roamOk = !residentSet_.nearIsland({ at.x, at.y, at.z }, botresident::ROAM_RADIUS, island);
		}
		anchors.push_back({player->getPosition(), roamOk, keepout, player->getID(), isBot}); // #303: isBot = a camera
	}

	// BOT_AMBIENT_ROAM headless testing: the synthetic anchor joins the REAL anchor list here
	// rather than being special-cased at each use site. That is the whole point — it then forms
	// clusters, accrues density counts and acts as a camera for wouldBeSeenByAnchor exactly like
	// a player would, so a headless run exercises the same code a live one does instead of a
	// parallel path that could drift from it.
	if (roamDebugAnchor_.x > 0) {
		bool dbgOk = true, dbgKeep = false;
		guardAnchor(0, roamDebugAnchor_, dbgOk, dbgKeep); // #32: the synthetic anchor obeys the guard too
		anchors.push_back({roamDebugAnchor_, dbgOk, dbgKeep});
	}
	for (const auto& [id, w] : anchorLastWhy_) {
		if (!anchorWhyNow.count(id)) {
			botlog::debug("[BotEngine] [ROAM] anchor_eligible id={} was={}", id, placeWhyName(static_cast<PlaceWhy>(w)));
		}
	}
	anchorLastWhy_.swap(anchorWhyNow);

	// Keep the raw anchor list for shouldGateWake's outerLimitPct=0 band rule
	// (min-Chebyshev-to-ANY-anchor; see currentAnchorPts_ declaration for why
	// centroids are the wrong geometry for that check).
	currentAnchorPts_.clear();
	roamAnchorPts_.clear();
	roamSuppressedPts_.clear();
	s_anchorCamId.clear();   // #303: parallel to currentAnchorPts_ (see proxBiasCheb)
	s_anchorCamCount = 0;
	roamAnchorsNow_ = 0;
	roamAnchorsOutsideCityNow_ = 0;
	for (const auto& a : anchors) {
		currentAnchorPts_.push_back(a.p);
		s_anchorCamId.push_back(a.cam ? a.id : 0);
		if (a.cam) s_anchorCamCount++;
		if (a.roamOk) {
			roamAnchorPts_.push_back(a.p);
			// #71 gauge: roam-eligible anchors outside a city area (0 with botAmbientCitiesOnly on).
			roamAnchorsNow_++;
			if (g_worldAreas().ready() && !g_worldAreas().isCity(a.p)) roamAnchorsOutsideCityNow_++;
		}
		if (a.keepout) {
			// The other half of the suppression, and the one that owns GEOMETRY rather than
			// targeting: roam may not stage into, walk into, or linger inside the neighbourhood of
			// a spawn somebody is working, whichever anchor the injection was raised for. Tested
			// independently of roamOk because it is a subset of it, not its complement — a quest
			// patrol is ineligible without being a spawn.
			roamSuppressedPts_.push_back(a.p);
		}
	}
	roamSuppressedNow_ = static_cast<uint32_t>(roamSuppressedPts_.size());
	// #275: which anchors appeared or jumped just now (login, camera login, teleport, floor change).
	{
		std::vector<std::pair<uint32_t, Position>> ids;
		ids.reserve(anchors.size());
		for (const auto& a : anchors) ids.emplace_back(a.id, a.p);
		inViewTrackAnchors(ids);
	}

	// Union-find clustering: anchors within clusterRadius (Chebyshev) merge.
	// Trivial size (≤8 anchors typical); O(N²) is fine.
	std::vector<int32_t> parent(anchors.size());
	std::iota(parent.begin(), parent.end(), 0);
	auto find = [&](int32_t x) {
		while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; }
		return x;
	};
	auto unite = [&](int32_t a, int32_t b) {
		a = find(a); b = find(b);
		if (a != b) parent[b] = a;
	};
	for (size_t i = 0; i < anchors.size(); ++i) {
		for (size_t j = i + 1; j < anchors.size(); ++j) {
			const int32_t dx = std::abs(static_cast<int32_t>(anchors[i].p.x) - static_cast<int32_t>(anchors[j].p.x));
			const int32_t dy = std::abs(static_cast<int32_t>(anchors[i].p.y) - static_cast<int32_t>(anchors[j].p.y));
			if (dx <= clusterRadius && dy <= clusterRadius) unite(static_cast<int32_t>(i), static_cast<int32_t>(j));
		}
	}

	// Aggregate members per cluster, compute centroid (mean position).
	std::unordered_map<int32_t, std::vector<int32_t>> clusterMembers;
	for (size_t i = 0; i < anchors.size(); ++i) {
		clusterMembers[find(static_cast<int32_t>(i))].push_back(static_cast<int32_t>(i));
	}
	for (auto& [root, members] : clusterMembers) {
		int64_t sx = 0, sy = 0, sz = 0;
		for (int32_t idx : members) {
			sx += anchors[idx].p.x;
			sy += anchors[idx].p.y;
			sz += anchors[idx].p.z;
		}
		// BOT_AMBIENT_ROAM: record roam-eligibility as CLUSTER MEMBERSHIP while the member list is
		// still in hand. Deriving it later from a radius test against the centroid is a proxy that
		// errs both ways — outerRadius re-admits the cross-cluster targeting the gate exists to
		// stop, and midRadius can skip a legitimate anchor at the end of an elongated union-find
		// chain. Membership is exact and costs one field.
		Position roamAnchorOfCluster;
		bool clusterHasRoamOk = false;
		for (int32_t idx : members) {
			if (anchors[idx].roamOk) {
				roamAnchorOfCluster = anchors[idx].p;
				clusterHasRoamOk = true;
				break;
			}
		}
		const int32_t n = static_cast<int32_t>(members.size());
		AnchorCluster cluster;
		cluster.hasRoamAnchor = clusterHasRoamOk;
		cluster.roamAnchor = roamAnchorOfCluster;
		cluster.centroid = Position(static_cast<uint16_t>(sx / n), static_cast<uint16_t>(sy / n), static_cast<uint8_t>(sz / n));
		cluster.anchorCount = static_cast<uint32_t>(n);
		cluster.counts = {0, 0, 0};
		// Seed peakCounts from a surviving previous cluster at the same centroid (within
		// clusterRadius), so the 60s periodic summary tracks peaks across refreshes
		// instead of resetting every 100ms.
		cluster.peakCounts = {0, 0, 0};
		for (const auto& prev : prevAnchors) {
			const int32_t dx = std::abs(static_cast<int32_t>(prev.centroid.x) - static_cast<int32_t>(cluster.centroid.x));
			const int32_t dy = std::abs(static_cast<int32_t>(prev.centroid.y) - static_cast<int32_t>(cluster.centroid.y));
			if (dx <= clusterRadius && dy <= clusterRadius) {
				cluster.peakCounts = prev.peakCounts;
				break;
			}
		}
		currentAnchors_.push_back(cluster);
	}

	// Count currently-awake bots in each ring of each cluster. Iterate bots_ once,
	// classify against every cluster.
	// Fix #12: AdvStone chest (mode 1) and dummy (mode 2) bots are EXCLUDED from
	// the density count — they legitimately cluster on a few tiles and would
	// otherwise crowd out the cap for other island bots (idle/dwelling), making
	// the cluster appear over-capacity when it's not really.
	for (const auto& bot : bots_) {
		if (bot.hibernated || !bot.active || bot.resident) continue;  // only awake bots count against caps
		if (isOnAdvStoneIsland(bot.currentPos)
		    && (bot.advStoneDwellMode == 1 || bot.advStoneDwellMode == 2)) continue;
		for (auto& cluster : currentAnchors_) {
			const int32_t dx = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(cluster.centroid.x));
			const int32_t dy = std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(cluster.centroid.y));
			const int32_t cheb = std::max(dx, dy);
			if (cheb > outerRadius) continue;
			// BOT_AMBIENT_ROAM: a ledgered bot is counted in BOTH arrays. The organic arm of the
			// cap subtracts roamCounts, so roamers occupy their own reserve instead of eating the
			// budget ordinary proximity wakes draw from. Membership comes from the LEDGER, not the
			// live session, because a bot whose session ended but which is still awake beside the
			// player is still one of the extra bodies the reserve paid for.
			const bool ledgered = s_roamLedger.count(bot.guid) != 0;
			cluster.counts[2]++;  // bot in outer ring
			if (ledgered) cluster.roamCounts[2]++;
			if (cheb <= midRadius)   { cluster.counts[1]++; if (ledgered) cluster.roamCounts[1]++; }
			if (cheb <= innerRadius) { cluster.counts[0]++; if (ledgered) cluster.roamCounts[0]++; }
		}
	}

	// Update peaks (after counting) so periodic [DENSITY] reflects observed peak.
	for (auto& cluster : currentAnchors_) {
		for (int i = 0; i < 3; ++i) {
			if (cluster.counts[i] > cluster.peakCounts[i]) cluster.peakCounts[i] = cluster.counts[i];
		}
	}

	// Log [DENSITY] cluster_dissolve for any previous cluster with no surviving match.
	for (const auto& prev : prevAnchors) {
		bool survived = false;
		for (const auto& cur : currentAnchors_) {
			const int32_t dx = std::abs(static_cast<int32_t>(prev.centroid.x) - static_cast<int32_t>(cur.centroid.x));
			const int32_t dy = std::abs(static_cast<int32_t>(prev.centroid.y) - static_cast<int32_t>(cur.centroid.y));
			if (dx <= clusterRadius && dy <= clusterRadius) { survived = true; break; }
		}
		if (!survived) {
			botlog::debug("[DENSITY] cluster_dissolve centroid=({},{},{}) prev_counts=[{},{},{}] prev_anchors={}",
				prev.centroid.x, prev.centroid.y, prev.centroid.z,
				prev.counts[0], prev.counts[1], prev.counts[2], prev.anchorCount);
		}
	}

	anchorsRefreshedAt_ = now;

	// Periodic [PROXBIAS] summary every 60s (player-proximity weighting, 2026-06-15):
	// selection-tier tallies, hunt near-player supply (eligible vs reserved — reservation-
	// throttle diagnostic), and a per-town hibernated histogram (mass-migration / depletion
	// watch). Counters reset after logging.
	if (now - s_lastProxPeriodicLogMs > 60000) {
		s_lastProxPeriodicLogMs = now;
		const uint64_t selTot = s_proxSelNear + s_proxSelMid + s_proxSelFar;
		if (selTot > 0 || s_proxHuntNearEligible > 0 || s_proxHuntNearReserved > 0) {
			botlog::debug("[PROXBIAS] summary sel_near={} sel_mid={} sel_far={} hunt_near_eligible={} hunt_near_reserved={} anchors={}",
				s_proxSelNear, s_proxSelMid, s_proxSelFar,
				s_proxHuntNearEligible, s_proxHuntNearReserved, currentAnchorPts_.size());
			std::unordered_map<uint32_t, uint32_t> townHib;
			for (const auto& b : bots_) {
				if (b.hibernated) townHib[b.townId]++;
			}
			std::vector<std::pair<uint32_t, uint32_t>> sorted(townHib.begin(), townHib.end());
			std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
			std::string hist;
			for (size_t i = 0; i < sorted.size() && i < 8; ++i) {
				if (!hist.empty()) hist += " ";
				hist += fmt::format("t{}={}", sorted[i].first, sorted[i].second);
			}
			botlog::debug("[PROXBIAS] hib_by_town(top8) {}", hist);
		}
		s_proxSelNear = s_proxSelMid = s_proxSelFar = 0;
		s_proxHuntNearEligible = s_proxHuntNearReserved = 0;

		// #303: camera budgets. Drop windows that are over (a camera that went away), then report.
		uint32_t camsFull = 0, camsOpen = 0;
		std::string camList;
		for (auto it = s_proxCamBudget.begin(); it != s_proxCamBudget.end();) {
			if (now - it->second.windowStartMs >= s_proxCamWindowMs) {
				it = s_proxCamBudget.erase(it);
				continue;
			}
			camsOpen++;
			const bool full = static_cast<int32_t>(it->second.bots.size()) >= s_proxCamCap;
			if (full) camsFull++;
			if (camList.size() < 200) {
				camList += fmt::format(" {}:{}{}", it->first, it->second.bots.size(), full ? "F" : "");
			}
			++it;
		}
		if (s_anchorCamCount > 0 || camsOpen > 0 || s_proxCamCharged60s > 0) {
			botlog::debug("[PROXCAM] summary cap={} on={} window={}s cams_now={} budgets={} full={} drawn60s={} denied60s={} wakeprox={} |{}",
				s_proxCamCap, s_proxCamCapOn ? 1 : 0, s_proxCamWindowMs / 1000, s_anchorCamCount, camsOpen, camsFull,
				s_proxCamCharged60s, s_proxCamDenied60s, s_wakeProximityOn ? "on" : "off", camList);
		}
		s_proxCamCharged60s = 0;
		s_proxCamDenied60s = 0;
	}

	// Periodic [DENSITY] summary every 60s. Logs current snapshot + peak-since-last-log.
	if (now - s_lastDensityPeriodicLogMs > 60000) {
		s_lastDensityPeriodicLogMs = now;
		for (auto& cluster : currentAnchors_) {
			botlog::debug("[DENSITY] periodic centroid=({},{},{}) anchors={} counts_now=[{},{},{}] counts_peak=[{},{},{}]",
				cluster.centroid.x, cluster.centroid.y, cluster.centroid.z,
				cluster.anchorCount,
				cluster.counts[0], cluster.counts[1], cluster.counts[2],
				cluster.peakCounts[0], cluster.peakCounts[1], cluster.peakCounts[2]);
			// Reset peak after logging so next interval tracks its own peak.
			cluster.peakCounts = cluster.counts;
		}
	}
}

std::vector<std::string> BotEngine::getActiveBotNames() const {
	std::vector<std::string> out;
	out.reserve(bots_.size());
	for (const auto &bot : bots_) {
		// `bot.active` is set at registerBot, never cleared until unregisterBot —
		// so this returns a stable list regardless of whether the bot is currently
		// hibernated or awake or mid-transition. Cast list filters out bots in
		// transition states with the old broadcasting filter; this avoids that.
		if (bot.active && !bot.name.empty() && !bot.resident) {
			out.push_back(bot.name);
		}
	}
	return out;
}

std::vector<std::string> BotEngine::getResidentNames() const {
	std::vector<std::string> out;
	for (const auto& bot : bots_) {
		if (bot.resident && bot.active && !bot.name.empty()) {
			out.push_back(bot.name);
		}
	}
	return out;
}

std::vector<uint32_t> BotEngine::getActiveBotGuids() const {
	std::vector<uint32_t> out;
	out.reserve(bots_.size());
	for (const auto &bot : bots_) {
		if (bot.active && !bot.name.empty()) {
			out.push_back(bot.guid);
		}
	}
	return out;
}

uint32_t BotEngine::getOnlineBotTarget(uint32_t loaded) const {
	if (!g_configManager().getBoolean(BOT_POPULATION_TIME_OF_DAY)) {
		return loaded;
	}
	return static_cast<uint32_t>(botPopulationTarget(loaded).target);
}

size_t BotEngine::getHibernatedBotCount() const {
	size_t n = 0;
	for (const auto &bot : bots_) {
		if (bot.active && bot.hibernated) {
			++n;
		}
	}
	return n;
}

// ============================================================================
// Player spawn-claim
// ============================================================================

// True if scriptId — or any non-empty spawnGroup sibling — is currently player-claimed
// and not expired. Lazily erases expired entries it walks past (defense-in-depth vs the
// periodic tick sweep). Consulted at every bot hunt-assignment gate.
// "In town" for roam-suppression purposes: close enough to a town temple that ambient traffic still
// belongs there. Someone who claims a spawn and then stands in the depot sorting their backpack has
// not asked for an empty city — the quiet they want starts when they head out. findNearestTown
// cannot answer this alone: it returns the closest town at ANY distance, so the radius must be an
// explicit test rather than a lookup.
bool BotEngine::isInTownArea(const Position& p) const {
	// Horizontal proximity alone is not enough: sewers and under-temple complexes sit directly
	// beneath the temple, and roam is cross-floor, so a purely 2D test would call a player hunting
	// in the sewers "in town" and keep sending wanderers down to them.
	//
	// But a flat surface cutoff is just as wrong in the other direction — six of this map's towns
	// have their STREETS underground (Kazordoon at z11, town 27 at z14; see getCityWalkZ). A flat
	// `z > 7 -> not in town` rule would classify a player standing in the Kazordoon depot as out of
	// town and suppress roam inside the city, which is the precise opposite of the intent.
	//
	// So compare the player's floor against that town's own walking level, falling back to the
	// temple's floor for towns absent from the table. ±1 keeps upstairs and cellar tiles inside the
	// city while still excluding anything deeper.
	// Cheapest first, and each rule answers "is this somewhere people gather" from a different
	// angle, because no single one covers the map.
	//
	// 1. A protection zone is the game's OWN marker for safe, town-like ground. It needs no table
	//    and is right by construction for temples, depots and most city cores.
	if (auto tile = g_game().map.getTile(p); tile && tile->hasFlag(TILESTATE_PROTECTIONZONE)) {
		return true;
	}

	// 2. Near a town temple, on a floor compatible with that town's street level.
	const auto& walkZ = getCityWalkZ();
	for (const auto& [id, town] : g_game().map.towns.getTowns()) {
		if (id == 0 || !town) continue;
		const auto tp = town->getTemplePosition();
		const int32_t d = std::max(std::abs(static_cast<int32_t>(p.x) - static_cast<int32_t>(tp.x)),
		                           std::abs(static_cast<int32_t>(p.y) - static_cast<int32_t>(tp.y)));
		if (d > ROAM_TOWN_RADIUS) continue;
		auto wit = walkZ.find(id);
		const int32_t cityZ = (wit != walkZ.end()) ? static_cast<int32_t>(wit->second)
		                                          : static_cast<int32_t>(tp.z);
		const int32_t dz = static_cast<int32_t>(p.z) - cityZ;
		// ASYMMETRIC on purpose. A symmetric ±1 reopens the case this z test exists to close:
		// surface-town sewers sit at exactly cityZ+1, and town sewers are claimable spawns (the
		// Thais and Venore rotworms are the canonical low-level claim), so ±1 would leave the most
		// common hunt-in-town-sewers case unsuppressed.
		//
		// Upper floors of town buildings are ABOVE street level, so cityZ-1 is accepted outright.
		// Below street level is accepted only when the tile is a protection zone — that is exactly
		// what separates a temple or depot cellar from a sewer, since sewers are never PZ.
		//
		// The two errors are not symmetric either, which decides the shape: under-suppression is
		// the user-visible complaint (wanderers arriving at the spawn you claimed), while
		// over-suppression is invisible (a flagged player upstairs gets slightly less ambient
		// traffic). Prefer the invisible error.
		if (dz == 0 || dz == -1) return true;
		if (dz == 1) {
			// (the PZ case is already handled by rule 1 above)
			continue;
		}
	}

	// 3. Standing among NPCs. This is the rule that makes the test work for places the towns
	//    table cannot describe. Marapur is the worked example: it is town 28 with a recorded street
	//    level of z7, it owns ZERO city POI rows, and its hub is spread across z2/z4/z5/z6 — so a
	//    player at (33777,32754,5) fails both rules above and would be treated as out in the wild,
	//    suppressing exactly the ambient traffic a city centre should have. It has three NPCs on
	//    that floor within 23 tiles, so this rule places it correctly with no table to maintain.
	//
	//    Same floor only, and a tight radius: "shopkeepers are around me" is the claim being made,
	//    and a lone quest NPC parked in a dungeon should not turn that dungeon into a town. Last
	//    because it is the most expensive, and it only ever runs for a hunt-flagged player.
	int32_t npcsNear = 0;
	for (const auto& [name, instances] : npcAnchors_) {
		for (const auto& a : instances) {
			if (a.npcPos.z != p.z) continue;
			const int32_t d = std::max(std::abs(static_cast<int32_t>(p.x) - static_cast<int32_t>(a.npcPos.x)),
			                           std::abs(static_cast<int32_t>(p.y) - static_cast<int32_t>(a.npcPos.y)));
			// TWO of them, not one. The anchor table is built from every NPC in the world, so a
			// single instance is satisfied by a dungeon hermit or a fortress trader — which would
			// make this rule do the exact thing its own comment says it must not. Djinn fortresses
			// and Nargor are the sharp cases: NPCs and monsters sharing a room. Marapur has three
			// on z5, so the worked example still passes.
			if (d <= ROAM_TOWN_NPC_RADIUS && ++npcsNear >= 2) return true;
		}
	}
	return false;
}

// True when a spawn sits close enough to a hunt-flagged, out-of-town player that offering it to a
// bot would send a stranger into their hunt.
//
// This exists because the selector does the OPPOSITE by default: candidate spawns are weighted by
// proximity to anchors, so claiming a spawn and standing on it actively attracts bots to every
// script around you. isScriptPlayerClaimed already blocks the ONE script a successful claim
// resolved to; this covers the two holes it leaves — neighbouring spawns whose patrol runs past
// you, and a claim that resolved to nothing at all, which writes no claim row and therefore blocks
// nothing. Here the flag alone is sufficient, which is precisely the case the user called out.
//
// Sampled the same way the proximity weighting samples, so cost is bounded by proxSampleCap rather
// than patrol length — and free entirely when nobody is flagged.
bool BotEngine::isScriptHuntRepelled(const HuntScript& s) const {
	if (huntRepelPts_.empty()) return false;
	huntRepelEvaluated_++;
	const auto& wps = s.patrolWaypoints;
	const size_t n = wps.size();
	if (n == 0) return false;
	const size_t cap = static_cast<size_t>(std::max(2, livenessCfg_.proxSampleCap));
	const size_t stride = (n <= cap) ? 1 : (n - 1) / (cap - 1);
	auto nearAny = [&](const Position& wp) {
		for (const auto& r : huntRepelPts_) {
			const int32_t d = std::max(std::abs(static_cast<int32_t>(wp.x) - static_cast<int32_t>(r.x)),
			                           std::abs(static_cast<int32_t>(wp.y) - static_cast<int32_t>(r.y)));
			if (d <= HUNT_REPEL_TILES) return true;
		}
		return false;
	};
	for (size_t i = 0; i < n; i += stride) {
		if (nearAny(wps[i].pos)) { huntRepelRejected_++; return true; }
	}
	if (nearAny(wps[n - 1].pos)) { huntRepelRejected_++; return true; }  // last, as the sampler does
	return false;
}

// BOT_AMBIENT_ROAM. "Is this bot in among the monsters right now?"
//
// Written as a derivation rather than a field read because the field does not exist for half the
// bots that need it. Only a hunt-phase MACHINE writes huntPhase (beginHuntPhase), and in a bot-led
// party hunt only the LEADER runs one: members sit in BotAIState::PARTY carrying whatever phase
// they were conscripted with, and the leader->member mirror that the previous version of this test
// relied on exists solely in virtualAdvancePartyHunt — the hibernated sim. Live, it never ran, so
// the suppression was a no-op for every cast-watched party member, which is exactly the population
// most likely to have a viewer attached. Asking the leader is the fix that cannot rot: it reads the
// authority instead of a copy.
//
// The reservation, not the state enum, carries the first clause. A hunt in progress is
// huntScriptId > 0, and PvP can move a patrolling bot through COMBAT / FLEEING / PK_ATTACK without
// touching huntPhase (doSelfDefense sets state; exitCombat restores HUNTING). Testing the
// reservation keeps the spawn protected across that window instead of opening it for the duration
// of a fight.
bool BotEngine::isBotSpawnEngaged(const BotState& b, const HuntScript** outScript) const {
	// Resolve the script id of whichever bot is actually running the hunt, then answer once at the
	// bottom. Written this way so the leader derivation below has exactly one exit that fills
	// outScript — an early `return true` per branch is how the two answers drift apart.
	uint32_t workedId = 0;
	if (b.huntScriptId > 0 && b.huntPhase == HuntPhase::PATROLLING) {
		workedId = b.huntScriptId;
	} else if (b.state == BotAIState::PARTY) {
		workedId = partyLeaderWorkedScriptId(b);
	}
	if (workedId == 0) return false;
	if (outScript) {
		for (const auto& s : huntScripts_) {
			if (s.id == workedId) { *outScript = &s; break; }
		}
	}
	return true;
}

// The leader half of isBotSpawnEngaged, split out only so that function has one exit.
uint32_t BotEngine::partyLeaderWorkedScriptId(const BotState& b) const {
	// partyLeaderGuid is the direct link; the session map is the fallback for a member whose field
	// was cleared by a teardown that has not finished.
	uint32_t leaderGuid = b.partyLeaderGuid;
	if (leaderGuid == 0) {
		if (auto ph = s_botToPartyHunt.find(b.guid); ph != s_botToPartyHunt.end()) {
			if (auto lg = s_partyHuntLeaderGuid.find(ph->second); lg != s_partyHuntLeaderGuid.end()) {
				leaderGuid = lg->second;
			}
		}
	}
	if (leaderGuid == 0 || leaderGuid == b.guid) return 0;  // human-led party, or self-reference
	auto it = guidToIndex_.find(leaderGuid);
	if (it == guidToIndex_.end()) return 0;
	const BotState& leader = bots_[it->second];
	if (leader.huntScriptId > 0 && leader.huntPhase == HuntPhase::PATROLLING) return leader.huntScriptId;
	return 0;
}

bool BotEngine::isPlayerHuntEngaged(uint32_t guid) const {
	auto it = playerHuntEngaged_.find(guid);
	return it != playerHuntEngaged_.end() && OTSYS_TIME() < it->second;
}

// Stamped by the claim command on EVERY invocation, successful or not. A player who typed the
// command has announced they are hunting; whether the engine could map their spawn to a known
// script is our problem, not theirs, and should not decide whether strangers wander past them.
void BotEngine::markPlayerHuntEngaged(uint32_t guid) {
	playerHuntEngaged_[guid] = OTSYS_TIME() + PLAYER_CLAIM_DURATION_MS;
}

bool BotEngine::isScriptPlayerClaimed(uint32_t scriptId, const std::string& spawnGroup) {
	int64_t now = OTSYS_TIME();
	auto it = playerClaims_.find(scriptId);
	if (it != playerClaims_.end()) {
		if (now >= it->second.expiresAt) {
			playerClaims_.erase(it);
		} else {
			return true;
		}
	}
	if (!spawnGroup.empty()) {
		for (auto j = playerClaims_.begin(); j != playerClaims_.end();) {
			if (now >= j->second.expiresAt) {
				j = playerClaims_.erase(j);
				continue;
			}
			if (j->second.spawnGroup == spawnGroup) {
				return true;
			}
			++j;
		}
	}
	return false;
}

// Find the hunt script whose spawn a position is standing in: min Chebyshev distance from
// pos to any patrol waypoint of an enabled "hunt" script, hard-gated to the same z. Fills
// the best + runner-up (for ambiguity detection). Returns nullptr if nothing is in range
// of the caller's threshold check (bestDist is set so the caller can apply PLAYER_CLAIM_MAX_DIST).
const HuntScript* BotEngine::detectClaimableScript(const Position& pos, int32_t& bestDist, const HuntScript*& runnerUp, int32_t& runnerUpDist) {
	const HuntScript* best = nullptr;
	bestDist = INT32_MAX;
	runnerUp = nullptr;
	runnerUpDist = INT32_MAX;
	for (const auto& s : huntScripts_) {
		if (!s.enabled) continue;
		if (s.patrolWaypoints.empty()) continue;
		if (s.scriptCategory != "hunt") continue;
		int32_t sd = INT32_MAX;
		for (const auto& wp : s.patrolWaypoints) {
			if (wp.pos.z != pos.z) continue; // hard same-floor gate
			int32_t d = std::max(
				std::abs(static_cast<int32_t>(pos.x) - static_cast<int32_t>(wp.pos.x)),
				std::abs(static_cast<int32_t>(pos.y) - static_cast<int32_t>(wp.pos.y)));
			if (d < sd) sd = d;
		}
		if (sd == INT32_MAX) continue; // no patrol waypoint on the player's floor
		if (sd < bestDist) {
			runnerUp = best;
			runnerUpDist = bestDist;
			best = &s;
			bestDist = sd;
		} else if (sd < runnerUpDist) {
			runnerUp = &s;
			runnerUpDist = sd;
		}
	}
	return best;
}

// Evict whichever bot currently reserves a script (and/or its spawnGroup), sending it to
// temple + IDLE. Mirrors the partyhunt force-clear template (1-bot-per-spawn reservation).
// Returns true if a reservation existed (kickedName set to the kicked bot, "" if the holder
// could not be resolved and the reservation was just released directly).
bool BotEngine::kickSpawnHolder(const HuntScript& script, const std::string& reason, std::string& kickedName) {
	kickedName.clear();

	auto evict = [&](uint32_t holderGuid) -> bool {
		auto holderIt = guidToIndex_.find(holderGuid);
		if (holderIt == guidToIndex_.end()) return false;
		auto& holderBot = bots_[holderIt->second];
		auto hp = holderBot.getPlayer();
		kickedName = hp ? hp->getName() : holderBot.name;
		abortHunt(holderBot, reason); // releases activeHunts_/activeSpawnGroups_, dissolves party if leader
		holderBot.state = BotAIState::IDLE;
		holderBot.hasWalkTarget = false;
		if (hp) { // hibernated holder has no Player — lock already freed, skip teleport
			auto templePos = hp->getTemplePosition();
			BOT_RESCUE_TELEPORT(holderBot, hp, templePos, true); // #104: the claimer is usually watching
			holderBot.currentPos = templePos;
			holderBot.lastPos = templePos;
		}
		return true;
	};

	bool kicked = false;
	uint32_t ahHolder = 0;
	auto ahIt = activeHunts_.find(script.id);
	if (ahIt != activeHunts_.end()) {
		ahHolder = ahIt->second; // capture before abortHunt invalidates the map entry
		if (!evict(ahHolder)) {  // holder bot not resolvable — release the reservation directly
			activeHunts_.erase(script.id);
			if (!script.spawnGroup.empty()) activeSpawnGroups_.erase(script.spawnGroup);
		}
		kicked = true;
	}
	// A different script sharing this spawnGroup may still hold the physical-spawn lock.
	if (!script.spawnGroup.empty()) {
		auto sgIt = activeSpawnGroups_.find(script.spawnGroup);
		if (sgIt != activeSpawnGroups_.end() && sgIt->second != ahHolder) {
			uint32_t sgHolder = sgIt->second;
			if (!evict(sgHolder)) {
				activeSpawnGroups_.erase(script.spawnGroup);
			}
			kicked = true;
		}
	}
	return kicked;
}

// ============================================================================
// Population scheduling
// ============================================================================

void BotEngine::doPopulationManagement() {
	int64_t now = OTSYS_TIME();

	// #429: end the NPC-talk defers nobody asks about any more (the bot stayed awake, or left the engine).
	if (!s_npcTalkHibSince.empty() && now - s_npcTalkSweepMs >= 1000) {
		s_npcTalkSweepMs = now;
		for (auto it = s_npcTalkHibSince.begin(); it != s_npcTalkHibSince.end();) {
			const auto next = std::next(it);
			const auto gi = guidToIndex_.find(it->first);
			if (gi == guidToIndex_.end() || !bots_[gi->second].active) {
				endNpcTalkDefer(it, now, "gone");
			} else if (now - it->second.lastAskMs > NPC_TALK_HIB_STREAK_GAP_MS) {
				endNpcTalkDefer(it, now, it->second.lastAnyAskMs > it->second.lastAskMs ? "refused" : "no_ask");
			}
			it = next;
		}
	}

	if (engineStartTime_ == 0) engineStartTime_ = now;

	// The roam / wake-density limits follow the curve (s_roamCurve; inert while the curve is off).
	updateRoamCurve(now);

	// config.lua botPopulationTimeOfDay. Off (the default) = everything below, unchanged.
	if (g_configManager().getBoolean(BOT_POPULATION_TIME_OF_DAY)) {
		doTimeOfDayPopulation(now);
		return;
	}

	// Phase 4: kill the boot ramp. Scheduler runs every 1s while activeCount < totalBots
	// (boot/load ramp), drops to 10s once population is full (steady state). With
	// POPULATION_RAMP_ENABLED=false, each pass activates ALL eligible bots in one shot,
	// so the cast list fills within ~25s of boot instead of ~17 minutes.
	uint32_t totalBotsForRate = countTotalBots();
	int64_t rateLimit = (totalBotsForRate > 0 && countActiveBots() < totalBotsForRate) ? 1000 : 10000;
	if (now - lastPopulationTick_ < rateLimit) return;
	lastPopulationTick_ = now;

	if (!schedulerEnabled_) return;

	uint32_t totalBots = countTotalBots();
	if (totalBots == 0) return;

	// Every loaded bot active (the time-of-day curve, when on, runs in doTimeOfDayPopulation).
	const int32_t targetCount = static_cast<int32_t>(totalBots);

	int32_t activeCount = static_cast<int32_t>(countActiveBots());
	int32_t delta = targetCount - activeCount;

	if (delta > 0) {
		// Need more bots — ramp limits activation to 2 per tick, otherwise activate all
		int32_t toActivate;
		if constexpr (POPULATION_RAMP_ENABLED) {
			toActivate = std::min(delta, 2);
		} else {
			toActivate = delta;
		}
		int32_t activated = 0;
		std::vector<size_t> inactiveIndices;
		for (size_t i = 0; i < bots_.size(); i++) {
			if (!bots_[i].active && bots_[i].guid > 0 && !bots_[i].resident) {
				inactiveIndices.push_back(i);
			}
		}
		// Fisher-Yates shuffle for random selection
		for (size_t i = inactiveIndices.size(); i > 1; i--) {
			size_t j = std::rand() % i;
			std::swap(inactiveIndices[i - 1], inactiveIndices[j]);
		}
		for (size_t i = 0; i < inactiveIndices.size() && activated < toActivate; i++) {
			if (activateBot(bots_[inactiveIndices[i]].guid)) {
				activated++;
			}
		}
		if (activated > 0) {
			botlog::debug("[BotScheduler] Activated {} bots (active: {} -> {}, target: {})",
				activated, activeCount, activeCount + activated, targetCount);
		}
	} else if (delta < 0) {
		// Too many bots — ramp limits deactivation to 2 per tick, otherwise deactivate all needed
		int32_t toDeactivate;
		if constexpr (POPULATION_RAMP_ENABLED) {
			toDeactivate = std::min(-delta, 2);
		} else {
			toDeactivate = -delta;
		}
		int32_t deactivated = 0;
		std::vector<size_t> eligibleIndices;
		for (size_t i = 0; i < bots_.size(); i++) {
			if (bots_[i].active && (bots_[i].state == BotAIState::IDLE || bots_[i].state == BotAIState::DWELLING)) {
				// #276: nor a pinned bot -- a pin holds it in the world for the operator.
				if (s_debugPinned.count(bots_[i].guid) > 0) continue;
				// #80 round 13: nor a guild-assist ally (logged as a hold; another bot is picked instead).
				if (!assistAllies_.empty() && assistHoldsBot(bots_[i].guid, "population")) continue;
				if (isRaidMember(bots_[i].guid)) continue;
				// #275: a lowered target logs bots out; never one somebody is looking at.
				if (s_inViewGuardOn && !bots_[i].hibernated && !currentAnchorPts_.empty()
				    && wouldBeSeenByAnchor(bots_[i].currentPos, WAKE_VISIBLE_MARGIN)) {
					s_inView60s.deactSkipped++;
					continue;
				}
				eligibleIndices.push_back(i);
			}
		}
		for (size_t i = eligibleIndices.size(); i > 1; i--) {
			size_t j = std::rand() % i;
			std::swap(eligibleIndices[i - 1], eligibleIndices[j]);
		}
		for (size_t i = 0; i < eligibleIndices.size() && deactivated < toDeactivate; i++) {
			if (deactivateBot(bots_[eligibleIndices[i]].guid)) {
				deactivated++;
			}
		}
		if (deactivated > 0) {
			botlog::debug("[BotScheduler] Deactivated {} bots (active: {} -> {}, target: {})",
				deactivated, activeCount, activeCount - deactivated, targetCount);
		}
	}
}

// The time-of-day population. The target is botPopulationTarget (24-hour curve, hard floor);
// the gap closes on 1 s passes while it is open (10 s once balanced), at most botPopulationStepPerMin
// bots a minute -- except activations during the boot window (botBootWarmStartWindowSec of process
// uptime), which fill the population as fast as the plain scheduler does. A logout is today's true
// offline (deactivateBot): IDLE/DWELLING only, never a pinned bot, a guild-assist ally or a bot a
// player sees (guard), and hibernated bots first, so most logouts happen off-screen. A login
// skips a bot whose last position is on someone's screen while the guard is on.
void BotEngine::doTimeOfDayPopulation(int64_t now) {
	const uint32_t loaded = countTotalBots();
	if (loaded == 0) {
		return;
	}
	const BotPopulationTarget t = botPopulationTarget(loaded);
	const int32_t activeCount = static_cast<int32_t>(countActiveBots());
	const int64_t rateLimit = activeCount != t.target ? 1000 : 10000;
	if (now - lastPopulationTick_ < rateLimit) {
		return;
	}
	const int64_t elapsedMs = std::clamp<int64_t>(lastPopulationTick_ == 0 ? 1000 : now - lastPopulationTick_, 1000, 10000);
	lastPopulationTick_ = now;
	popCurHour_ = t.hour;     // sticky bed decisions are per curve hour
	popCurTarget_ = t.target; // tickBedLogouts cancels only the surplus over this

	if (!t.curveOk) {
		const std::string curveStr = g_configManager().getString(BOT_POPULATION_HOURLY_PCT);
		if (popBadCurveReported_ != curveStr) {
			popBadCurveReported_ = curveStr;
			botlog::warn("[BOT_POP] botPopulationHourlyPct is not 24 comma-separated numbers 0..100 (\"{}\"): using 100 % every hour", curveStr);
		}
	}
	if (t.target != popLastLoggedTarget_ || now - popLastLogMs_ >= 300000) {
		popLastLoggedTarget_ = t.target;
		popLastLogMs_ = now;
		botlog::debug("[BOT_POP] hour={:02d}:{:02d}{} pct={} target={} floor={} online={} loaded={} scheduler={}{}", t.hour, t.minute, t.fakeHour ? " (fake)" : "", t.pct, t.target, t.floor, activeCount, loaded, schedulerEnabled_ ? "on" : "off",
			g_configManager().getNumber(BOT_POPULATION_BED_LOGOUT_PCT) > 0 ? " " + bedLogoutCounters() : std::string());
	}
	if (!schedulerEnabled_) {
		return;
	}

	const int32_t delta = t.target - activeCount;
	if (delta == 0) {
		return;
	}
	const int32_t stepPerMin = static_cast<int32_t>(g_configManager().getNumber(BOT_POPULATION_STEP_PER_MIN));
	const int32_t stepBudget = stepPerMin <= 0 ? std::abs(delta)
											   : std::max<int32_t>(1, static_cast<int32_t>(stepPerMin * elapsedMs / 60000));

	if (delta > 0) {
		const int64_t windowMs = std::max<int64_t>(0, g_configManager().getNumber(BOT_BOOT_WARM_WINDOW_SEC)) * 1000LL;
		const int64_t uptimeMs = OTSYS_TIME(true) - static_cast<int64_t>(ProtocolStatus::start);
		const bool boot = uptimeMs >= 0 && uptimeMs <= windowMs;
		const int32_t toActivate = boot ? delta : std::min(delta, stepBudget);
		std::vector<size_t> inactiveIndices;
		uint32_t skippedInView = 0;
		for (size_t i = 0; i < bots_.size(); i++) {
			if (bots_[i].active || bots_[i].guid == 0 || bots_[i].resident) {
				continue;
			}
			if (s_inViewGuardOn && !currentAnchorPts_.empty() && bots_[i].currentPos.x > 0
			    && wouldBeSeenByAnchor(bots_[i].currentPos, WAKE_VISIBLE_MARGIN)
			    && !g_game().getBedBySleeper(bots_[i].guid)) { // a login in a bed may be seen, like a player's
				skippedInView++;
				continue;
			}
			inactiveIndices.push_back(i);
		}
		for (size_t i = inactiveIndices.size(); i > 1; i--) {
			std::swap(inactiveIndices[i - 1], inactiveIndices[std::rand() % i]);
		}
		int32_t activated = 0;
		for (size_t i = 0; i < inactiveIndices.size() && activated < toActivate; i++) {
			const uint32_t guid = bots_[inactiveIndices[i]].guid;
			if (activateBot(guid)) {
				activated++;
			}
		}
		if (activated > 0 || skippedInView > 0) {
			botlog::debug("[BOT_POP] activated={} online={}->{} target={} step={} inViewSkipped={}", activated, activeCount, activeCount + activated, t.target, boot ? "boot" : std::to_string(toActivate), skippedInView);
		}
		return;
	}

	// Walkers on their way to a bed are already leaving: they only reduce the logout quota
	// (raw counts everywhere; the login branch above never sees them).
	const int32_t bedPct = std::clamp(static_cast<int32_t>(g_configManager().getNumber(BOT_POPULATION_BED_LOGOUT_PCT)), 0, 100);
	const char* bedOff = bedPct > 0 ? bedLogoutDisabledWhy() : "pct0";
	if (bedPct > 0 && bedOff && bedLogoutDisabledLogged_ != bedOff) {
		bedLogoutDisabledLogged_ = bedOff;
		botlog::debug("[BOT_POP] bed-logout disabled why={}", bedOff);
	}
	const bool bedOn = bedOff == nullptr;
	const int32_t pendingBeds = bedOn ? static_cast<int32_t>(bedLogouts_.size()) : 0;
	const int32_t toDeactivate = std::min(-delta - pendingBeds, stepBudget);
	if (toDeactivate <= 0) {
		return;
	}
	std::vector<size_t> eligibleIndices;
	std::vector<size_t> awakeInView; // may log out only through a bed (a visible, normal logout)
	uint32_t skippedInView = 0;
	for (size_t i = 0; i < bots_.size(); i++) {
		const auto &bot = bots_[i];
		if (!bot.active || (bot.state != BotAIState::IDLE && bot.state != BotAIState::DWELLING)) {
			continue;
		}
		// Only a bot between tasks logs out. IDLE also covers a running Adventurer's Stone trip, house,
		// shrine or event visit, and a bot logged out in one of those comes back where the trip's own
		// state (forcefield storage, house run, ...) is gone: re-activations stood on the Adventurer's
		// Guild forcefield with no stone storage (adventurers_guild.lua error) before this check.
		if (bot.advStoneActive || isOnAdvStoneIsland(bot.currentPos) || bot.partyHuntId != 0 || isHouseVisiting(bot.guid)
		    || isShrineVisiting(bot.guid) || ownedByRun(bot.guid) || isFishing(bot.guid)) {
			continue;
		}
		// Nor an ambient roamer. It is staged just off a player's screen, so the in-view guard
		// below does not hold it, and logging it out there wasted every injection at a low hour
		// (injected, removed 3 s later, the next one injected 4 s after that). A roamer leaves through
		// its own session end (walk-off, then hibernate), after which it is an ordinary candidate.
		if (s_roam.count(bot.guid) > 0) {
			continue;
		}
		// A bed-logout walker belongs to tickBedLogouts until it is logged out or aborted, and an
		// awake bot already lying in a bed is taken off the map by tickRealismTimers within 1.5 s. Both
		// used to be offered again: a walker whose house run had ended got a second walk, and a bot
		// lying down claimed and walked to the next bed (measured: 3 starts for one logout).
		if (bedLogouts_.count(bot.guid) > 0 || (!bot.hibernated && bedSleepers_.count(bot.guid) > 0)) {
			continue;
		}
		if (s_debugPinned.count(bot.guid) > 0) {
			continue;
		}
		if (!assistAllies_.empty() && assistHoldsBot(bot.guid, "population")) {
			continue;
		}
		if (s_inViewGuardOn && !bot.hibernated && !currentAnchorPts_.empty()
		    && wouldBeSeenByAnchor(bot.currentPos, WAKE_VISIBLE_MARGIN)) {
			if (bedOn) {
				awakeInView.push_back(i);
				continue;
			}
			s_inView60s.deactSkipped++;
			skippedInView++;
			continue;
		}
		eligibleIndices.push_back(i);
	}
	for (size_t i = eligibleIndices.size(); i > 1; i--) {
		std::swap(eligibleIndices[i - 1], eligibleIndices[std::rand() % i]);
	}
	// Hibernated bots first: they are out of the world already, so nobody sees them leave.
	std::stable_partition(eligibleIndices.begin(), eligibleIndices.end(), [this](size_t i) { return bots_[i].hibernated; });
	int32_t deactivated = 0, deactivatedHib = 0;
	if (!bedOn) {
		for (size_t i = 0; i < eligibleIndices.size() && deactivated < toDeactivate; i++) {
			const auto &bot = bots_[eligibleIndices[i]];
			const uint32_t guid = bot.guid;
			const bool wasHib = bot.hibernated;
			if (deactivateBot(guid)) {
				deactivated++;
				deactivatedHib += wasHib ? 1 : 0;
			}
		}
		if (deactivated > 0 || skippedInView > 0) {
			botlog::debug("[BOT_POP] deactivated={} (hibernated={}) online={}->{} target={} step={} eligible={} inViewSkipped={}", deactivated, deactivatedHib, activeCount, activeCount - deactivated, t.target, toDeactivate, eligibleIndices.size(), skippedInView);
		}
		return;
	}
	doBedAwarePopulationLogouts(eligibleIndices, awakeInView, toDeactivate, bedPct, t.target, activeCount, skippedInView);
}

// The logout half with bed logouts on. For each unit of the quota:
//  1. with probability awake/all, offered to a random awake candidate (in view or not) that has no
//     sticky miss/noBed/abort decision: a hit walks to its bed (the unit is consumed);
//  2. else (or on a miss) the next hibernated candidate, as today: a hit lies down unseen
//     (virtualBedLogout), a miss / no bed / seen bed is today's logout; a napper keeps its bed;
//  3. hibernated candidates used up: off-screen awake ones (a hit walks, else today's logout).
// An awake bot in view never gets a non-bed logout. Decisions are sticky (bedDecision_, per curve
// hour, <= 10 min). At most BED_LOGOUT_SCANS_PER_PASS bed scans per pass; a unit that needs one
// more is deferred to the next pass (no plain logout instead, which would dilute the roll).
void BotEngine::doBedAwarePopulationLogouts(const std::vector<size_t>& eligibleIndices, const std::vector<size_t>& awakeInView,
	int32_t toDeactivate, int32_t bedPct, int32_t target, int32_t activeCount, uint32_t skippedInView) {
	const int64_t now = OTSYS_TIME();
	std::vector<size_t> hib, awakeOff;
	for (const size_t i : eligibleIndices) {
		(bots_[i].hibernated ? hib : awakeOff).push_back(i);
	}
	// Awake candidates offered in step 1: no sticky non-hit decision, not held.
	auto stickyKind = [&](uint32_t guid, BedDecisionKind& kind) {
		const auto it = bedDecision_.find(guid);
		if (it == bedDecision_.end() || it->second.hour != popCurHour_ || now >= it->second.untilMs) return false;
		kind = it->second.kind;
		return true;
	};
	std::vector<size_t> awakePool;
	const std::vector<size_t>* awakeLists[] = { &awakeOff, &awakeInView };
	for (const auto* list : awakeLists) {
		for (const size_t i : *list) {
			BedDecisionKind k;
			if (stickyKind(bots_[i].guid, k) && k != BedDecisionKind::HIT) continue;
			if (bedLogoutHeldBy(bots_[i])) continue;
			awakePool.push_back(i);
		}
	}
	std::unordered_set<uint32_t> inViewSet;
	for (const size_t i : awakeInView) inViewSet.insert(bots_[i].guid);

	int32_t scans = 0;
	bool deferred = false;
	// Returns the decision for this bot (sticky); fills spot on HIT. `cap` = the scan cap was hit.
	auto decide = [&](BotState& bot, bool live, BedLogoutSpot& spot, bool& cap) -> BedDecisionKind {
		cap = false;
		BedDecisionKind k = BedDecisionKind::NO_BED;
		const bool sticky = stickyKind(bot.guid, k);
		if (sticky && k != BedDecisionKind::HIT) return k;
		if (bedLogoutHeldBy(bot)) return BedDecisionKind::NO_BED; // not stored: the hold may end
		if (scans >= BED_LOGOUT_SCANS_PER_PASS) {
			cap = true;
			return BedDecisionKind::NO_BED;
		}
		scans++;
		const bool found = findBedLogoutSpot(bot, live, spot);
		auto store = [&](BedDecisionKind kind) {
			bedDecision_[bot.guid] = BedDecision { kind, popCurHour_, sticky ? bedDecision_[bot.guid].untilMs : now + BED_DECISION_TTL_MS };
			return kind;
		};
		if (!found) {
			bedLogoutStats_.noBed++;
			return store(BedDecisionKind::NO_BED);
		}
		if (sticky) return BedDecisionKind::HIT; // same roll, a fresh bed
		if (!live && (wouldBeSeenByAnchor(spot.bed, WAKE_VISIBLE_MARGIN) || wouldBeSeenByAnchor(spot.stand, WAKE_VISIBLE_MARGIN))) {
			bedLogoutStats_.seenVirtual++;
			return store(BedDecisionKind::SEEN);
		}
		if (uniform_random(1, 100) <= bedPct) {
			bedLogoutStats_.rolledHit++;
			return store(BedDecisionKind::HIT);
		}
		bedLogoutStats_.rolledMiss++;
		return store(BedDecisionKind::MISS);
	};

	int32_t done = 0, deactivatedHib = 0, plain = 0, liveStarts = 0, virt = 0, napping = 0;
	std::unordered_set<uint32_t> used;
	size_t hibIdx = 0, offIdx = 0;
	while (done < toDeactivate && !deferred) {
		// 1. the awake share
		const size_t hibLeft = hib.size() - std::min(hibIdx, hib.size());
		const size_t all = awakePool.size() + hibLeft + (awakeOff.size() - std::min(offIdx, awakeOff.size()));
		if (!awakePool.empty() && all > 0 && uniform_random(1, static_cast<int32_t>(all)) <= static_cast<int32_t>(awakePool.size())) {
			const size_t pick = static_cast<size_t>(uniform_random(0, static_cast<int32_t>(awakePool.size()) - 1));
			const size_t bi = awakePool[pick];
			BotState& bot = bots_[bi];
			BedLogoutSpot spot;
			bool cap = false;
			const BedDecisionKind k = decide(bot, true, spot, cap);
			if (cap) {
				deferred = true;
				break;
			}
			awakePool.erase(awakePool.begin() + static_cast<std::ptrdiff_t>(pick));
			if (k == BedDecisionKind::HIT && startLiveBedLogout(bot, spot, false)) {
				used.insert(bot.guid);
				done++;
				liveStarts++;
				continue;
			}
			// A miss: an in-view bot stays; an off-screen one keeps its place behind the hibernated.
			if (inViewSet.count(bot.guid) > 0) skippedInView++;
		}
		// 2. hibernated first
		if (hibIdx < hib.size()) {
			BotState& bot = bots_[hib[hibIdx]];
			if (bedSleepers_.count(bot.guid) > 0) {
				// A napper: already in a bed, deactivateBot leaves it there.
				const Position bedPos = bedSleepers_[bot.guid].bedPos;
				if (deactivateBot(bot.guid)) {
					hibIdx++;
					done++;
					deactivatedHib++;
					napping++;
					bedLogoutStats_.napping++;
					botlog::debug("[BOT_POP] bed-logout bot='{}' guid={} bed={},{},{} how=napping seen=0", bot.name, bot.guid, bedPos.x,
						bedPos.y, bedPos.z);
				} else {
					hibIdx++;
				}
				continue;
			}
			BedLogoutSpot spot;
			bool cap = false;
			const BedDecisionKind k = decide(bot, false, spot, cap);
			if (cap) {
				deferred = true;
				break;
			}
			hibIdx++;
			if (k == BedDecisionKind::HIT && virtualBedLogout(bot, spot, "curve")) {
				done++;
				deactivatedHib++;
				virt++;
				continue;
			}
			if (deactivateBot(bot.guid)) {
				done++;
				deactivatedHib++;
				plain++;
			}
			continue;
		}
		// 3. off-screen awake bots after the hibernated ones
		if (offIdx < awakeOff.size()) {
			BotState& bot = bots_[awakeOff[offIdx]];
			if (used.count(bot.guid) > 0 || !bot.active || isHouseVisiting(bot.guid)) {
				offIdx++;
				continue;
			}
			BedLogoutSpot spot;
			bool cap = false;
			const BedDecisionKind k = decide(bot, true, spot, cap);
			if (cap) {
				deferred = true;
				break;
			}
			offIdx++;
			if (k == BedDecisionKind::HIT && startLiveBedLogout(bot, spot, false)) {
				done++;
				liveStarts++;
				continue;
			}
			if (deactivateBot(bot.guid)) {
				done++;
				plain++;
			}
			continue;
		}
		if (awakePool.empty()) break; // nothing left to offer
	}
	if (deferred) bedLogoutStats_.deferred++;
	if (done > 0 || skippedInView > 0 || deferred) {
		const int32_t loggedOut = done - liveStarts;
		botlog::debug("[BOT_POP] deactivated={} (hibernated={}) online={}->{} target={} step={} eligible={} inViewSkipped={} "
			"bed={} (live=0 virtual={} napping={}) plain={} walkStarts={} walking={} scans={}{}",
			loggedOut, deactivatedHib, activeCount, activeCount - loggedOut, target, toDeactivate, eligibleIndices.size() + awakeInView.size(),
			skippedInView, virt + napping, virt, napping, plain, liveStarts, bedLogouts_.size(), scans, deferred ? " deferred=1" : "");
	}
}

// ============================================================================
// Info / query methods
// ============================================================================

uint32_t BotEngine::countActiveBots() const {
	uint32_t count = 0;
	for (const auto& bot : bots_) {
		if (bot.active && !bot.resident) count++;
	}
	return count;
}

uint32_t BotEngine::countTotalBots() const {
	return static_cast<uint32_t>(bots_.size() - residents_.size());
}

// ============================================================================
// Liveness diagnostics (2026-06-09) — proximity inventory + population report
// ============================================================================
// Diagnose why few bots appear awake near a player. Output classifies the
// possible causes: bots NOT virtually near (population), bots gated by density
// cap, or wake attempts silently failing (placement / chooseWakePosition).

std::string BotEngine::buildProximityReport() {
	refreshAnchorsIfStale(100);
	const int32_t innerR = static_cast<int32_t>(g_configManager().getNumber(BOT_DENSITY_CAP_INNER_RADIUS));
	const int32_t midR   = static_cast<int32_t>(g_configManager().getNumber(BOT_DENSITY_CAP_MID_RADIUS));
	const int32_t outerR = static_cast<int32_t>(g_configManager().getNumber(BOT_DENSITY_CAP_OUTER_RADIUS));

	std::string out;
	if (currentAnchors_.empty()) {
		out = "[PROXIMITY] no active anchors (no real players online + no cast viewers)";
		return out;
	}

	for (const auto& cluster : currentAnchors_) {
		uint32_t innerHib = 0, innerAwake = 0;
		uint32_t midHib = 0, midAwake = 0;
		uint32_t outerHib = 0, outerAwake = 0;
		uint32_t sIdle = 0, sDwell = 0, sHunt = 0, sTravel = 0, sParty = 0, sCombat = 0;
		for (const auto& bot : bots_) {
			if (!bot.active) continue;
			const int32_t dx = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(cluster.centroid.x));
			const int32_t dy = std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(cluster.centroid.y));
			const int32_t cheb = std::max(dx, dy);
			if (cheb > outerR) continue;
			(bot.hibernated ? outerHib : outerAwake)++;
			if (cheb <= midR) (bot.hibernated ? midHib : midAwake)++;
			if (cheb <= innerR) (bot.hibernated ? innerHib : innerAwake)++;
			switch (bot.state) {
				case BotAIState::IDLE:      sIdle++;   break;
				case BotAIState::DWELLING:  sDwell++;  break;
				case BotAIState::HUNTING:   sHunt++;   break;
				case BotAIState::TRAVELING: sTravel++; break;
				case BotAIState::PARTY:     sParty++;  break;
				case BotAIState::COMBAT:    sCombat++; break;
				default: break;
			}
		}
		const uint32_t silentFail = (wakeTried60s_ >= wakeGated60s_ + wakeGranted60s_)
			? (wakeTried60s_ - wakeGated60s_ - wakeGranted60s_) : 0;
		out += fmt::format(
			"[PROXIMITY] anchor=({},{},{}) rings inner_hib={}/awake={} | mid_hib={}/awake={} | outer_hib={}/awake={}\n"
			"  wake_60s: tried={} granted={} gated={} silent_fail={} deferred={}\n"
			"  outer_states: IDLE={} DWELL={} HUNT={} TRAVEL={} PARTY={} COMBAT={}\n",
			cluster.centroid.x, cluster.centroid.y, cluster.centroid.z,
			innerHib, innerAwake, midHib, midAwake, outerHib, outerAwake,
			wakeTried60s_, wakeGranted60s_, wakeGated60s_, silentFail, wakeDeferred60s_,
			sIdle, sDwell, sHunt, sTravel, sParty, sCombat);
	}
	return out;
}

std::string BotEngine::buildTickPhaseHistogram() const {
	// Count active (non-hibernated) bots in each of the 30 tick-phase buckets. A roughly
	// uniform distribution confirms guid-phasing is spreading AI ticks across dispatcher windows.
	uint32_t buckets[BOT_TICK_PHASE_LCM] = {0};
	uint32_t total = 0;
	for (const auto& bot : bots_) {
		if (!bot.active || bot.hibernated) continue;
		buckets[bot.tickCounter % BOT_TICK_PHASE_LCM]++;
		total++;
	}
	uint32_t mn = total, mx = 0, nonEmpty = 0;
	for (uint32_t b : buckets) {
		if (b < mn) mn = b;
		if (b > mx) mx = b;
		if (b > 0) nonEmpty++;
	}
	double mean = total > 0 ? static_cast<double>(total) / BOT_TICK_PHASE_LCM : 0.0;
	std::string h;
	for (uint32_t i = 0; i < BOT_TICK_PHASE_LCM; i++) {
		h += fmt::format("{}{}", i == 0 ? "" : ",", buckets[i]);
	}
	return fmt::format("[TICK_PHASE] active={} buckets={} mean={:.1f} min={} max={} maxOverMean={:.2f} hist=[{}]",
		total, nonEmpty, mean, mn, mx, mean > 0 ? mx / mean : 0.0, h);
}

std::string BotEngine::buildPopulationReport() const {
	// Aggregate per-town counts by state. townId 0 means undetected/island.
	struct TownStats {
		std::string name;
		uint32_t total = 0, hib = 0, awake = 0;
		uint32_t sIdle = 0, sDwell = 0, sHunt = 0, sTravel = 0, sParty = 0, sCombat = 0;
	};
	std::unordered_map<uint32_t, TownStats> per;
	for (const auto& bot : bots_) {
		if (!bot.active) continue;
		auto& t = per[bot.townId];
		if (t.name.empty()) t.name = bot.townName.empty() ? fmt::format("town{}", bot.townId) : bot.townName;
		t.total++;
		(bot.hibernated ? t.hib : t.awake)++;
		switch (bot.state) {
			case BotAIState::IDLE:      t.sIdle++;   break;
			case BotAIState::DWELLING:  t.sDwell++;  break;
			case BotAIState::HUNTING:   t.sHunt++;   break;
			case BotAIState::TRAVELING: t.sTravel++; break;
			case BotAIState::PARTY:     t.sParty++;  break;
			case BotAIState::COMBAT:    t.sCombat++; break;
			default: break;
		}
	}
	std::string out = "[POPULATION] per-town (active bots only)\n";
	std::vector<std::pair<uint32_t, TownStats>> sorted(per.begin(), per.end());
	std::sort(sorted.begin(), sorted.end(),
		[](const auto& a, const auto& b) { return a.second.total > b.second.total; });
	for (const auto& [tid, t] : sorted) {
		out += fmt::format("  {} ({}): total={} hib={} awake={} | IDLE={} DWELL={} HUNT={} TRAVEL={} PARTY={} COMBAT={}\n",
			t.name, tid, t.total, t.hib, t.awake,
			t.sIdle, t.sDwell, t.sHunt, t.sTravel, t.sParty, t.sCombat);
	}
	return out;
}

void BotEngine::broadcastAdminLog(const std::string& multiline) {
	// Iterate players, send to anyone with admin access (GMs, GODs, etc.).
	// MESSAGE_GAMEMASTER_CONSOLE lands in the client's console / Server Log tab
	// only — no on-screen popup. Right choice for 60s periodic emissions that
	// would otherwise spam the bottom of the screen. Caller passes the full
	// multi-line string; sendTextMessage handles newlines.
	for (const auto& [id, player] : g_game().getPlayers()) {
		if (!player || !player->isAccessPlayer()) continue;
		player->sendTextMessage(MESSAGE_GAMEMASTER_CONSOLE, multiline);
	}
}

BotState* BotEngine::getBotState(uint32_t guid) {
	auto it = guidToIndex_.find(guid);
	if (it == guidToIndex_.end()) return nullptr;
	return &bots_[it->second];
}

std::string BotEngine::getStatusText(uint32_t guid) {
	auto* bot = getBotState(guid);
	if (!bot) return "";
	return buildStatusDetail(*bot);
}


// ============================================================================
// #284: hibernated positions to the DB (periodic, async, batched). See BotPositionStore.
// ============================================================================

namespace {
	// EVERY hibernated bot, active or not: BotPositionStore drops the entry of a guid missing here.
	// x == 0 (the virtual sim never stamped a position) is passed on and never written.
	std::vector<BotPositionStore::Row> hibernatedPositionRows(const std::vector<BotState>& bots) {
		std::vector<BotPositionStore::Row> rows;
		for (const auto& bot : bots) {
			if (!bot.hibernated) continue;
			rows.push_back({ bot.guid, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z });
		}
		return rows;
	}

	int64_t posFlushSteadyUs() {
		return std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
	}
}

void BotEngine::setBotHibernated(BotState& bot, bool hibernated) {
	bot.hibernated = hibernated;
	g_botPositionStore().setHibernated(bot.guid, hibernated);
}

void BotEngine::flushHibernatedPositions() {
	const int64_t t0 = posFlushSteadyUs();
	g_botPositionStore().flush(hibernatedPositionRows(bots_));
	const int64_t us = posFlushSteadyUs() - t0;
	posFlushRuns_++;
	posFlushDispUs_ += us;
	posFlushDispUsMax_ = std::max(posFlushDispUsMax_, us);
}

// Once per POSITION_FLUSH_PERIOD_MS: flush, then one [POS_FLUSH] line. The DB side of a flush lands
// on the worker after the call returns, so each line reports the statements that finished since the
// previous line (normally: the previous flush).
// Acceptance: failed=0 saveTimeouts=0 drift=0 overlap=0, dispUsMax < 5000, dbMsMax < 250.
void BotEngine::tickPositionFlush() {
	const int64_t now = OTSYS_TIME();
	if (posFlushNextMs_ == 0) {
		posFlushNextMs_ = now + POSITION_FLUSH_PERIOD_MS;
		return;
	}
	if (now < posFlushNextMs_) return;
	posFlushNextMs_ = now + POSITION_FLUSH_PERIOD_MS;
	if (posFlushOn_) {
		flushHibernatedPositions();
	}
	botlog::debug("[POS_FLUSH] 60s {}", positionFlushReport(true));
}

std::string BotEngine::positionFlushReport(bool reset) {
	const BotPositionStore::Stats st = reset ? g_botPositionStore().takeStats() : g_botPositionStore().peekStats();
	std::string out = fmt::format(
		"on={} runs={} flushes={} overlap={} candidates={} unchanged={} queued={} written={} maxRows={} stale={} "
		"busy={} failed={} drift={} stmts={} dbMs={:.1f} dbMsMax={:.1f} queueMsMax={:.1f} dispUs={} dispUsMax={} "
		"savesKept={} saveWaits={} saveWaitMsMax={:.1f} saveTimeouts={}",
		posFlushOn_ ? 1 : 0, posFlushRuns_, st.flushes, st.overlap, st.candidates, st.unchanged, st.queued, st.written,
		st.maxRows, st.stale, st.busy, st.failed, st.drift, st.statements, st.dbUs / 1000.0, st.dbUsMax / 1000.0,
		st.queueUsMax / 1000.0, posFlushDispUs_, posFlushDispUsMax_, st.savesKept, st.saveWaits,
		st.saveWaitUsMax / 1000.0, st.saveTimeouts);
	if (reset) {
		posFlushRuns_ = 0;
		posFlushDispUs_ = 0;
		posFlushDispUsMax_ = 0;
	}
	return out;
}

std::string BotEngine::positionFlushCommand(const std::string& args) {
	std::string arg = args;
	const size_t first = arg.find_first_not_of(' ');
	arg = first == std::string::npos ? std::string() : arg.substr(first);
	if (arg == "on" || arg == "off") {
		posFlushOn_ = (arg == "on");
		botlog::debug("[POS_FLUSH] switch {}", arg);
		return fmt::format("posflush {}", arg);
	}
	if (arg == "now") {
		flushHibernatedPositions();
		return fmt::format("posflush queued (rows go out async); {}", positionFlushReport(false));
	}
	// Kill-test probe: the in-memory (virtual) position of the first n hibernated bots, to compare
	// with players.posx/y/z after an ungraceful restart.
	if (arg == "dump" || arg.rfind("dump ", 0) == 0) {
		int n = 20;
		if (arg.size() > 5) n = std::clamp(std::atoi(arg.c_str() + 5), 1, 1000);
		int done = 0;
		const int64_t nowMs = OTSYS_TIME();
		for (const auto& bot : bots_) {
			if (!bot.hibernated || bot.currentPos.x == 0) continue;
			botlog::debug("[POS_FLUSH] dump t={} guid={} bot='{}' pos={},{},{}", nowMs, bot.guid, bot.name,
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
			if (++done >= n) break;
		}
		return fmt::format("posflush dump: {} rows to the journal", done);
	}
	if (arg.empty() || arg == "status") {
		return fmt::format("posflush period={}s next in {}s; {}", POSITION_FLUSH_PERIOD_MS / 1000,
			std::max<int64_t>(0, posFlushNextMs_ - OTSYS_TIME()) / 1000, positionFlushReport(false));
	}
	return "usage: posflush [status|on|off|now|dump [n]]";
}

// ============================================================================
// #283: an Adventurer's Stone trip over a restart (bot_state_persistence.adv_trip)
// ============================================================================

// The column comes with database/bots/crystal_bots.sql (part 27). Without it every
// statement leaves it out and a restart sends island bots home as before (#253). Asked once per
// engine load (a reload after the migration picks it up).
bool BotEngine::advTripColumn() {
	if (!advTripColumnKnown_) {
		advTripColumnKnown_ = true;
		auto res = Database::getInstance().storeQuery("SHOW COLUMNS FROM `bot_state_persistence` LIKE 'adv_trip'");
		advTripColumn_ = res != nullptr;
		botlog::debug("[ADVSTONE] persist column={}", advTripColumn_ ? 1 : 0);
	}
	return advTripColumn_;
}

// SQL literal: NULL (no trip) or 'v1;phase;routeIdx;idleAt;startTown;dwellLeftMs;mode;weapon;tx;ty;tz'.
// dwellLeftMs -1 = the dwell timer has not started (live mode 1/2 still walking to its tile).
std::string BotEngine::advTripEncode(const BotState& bot) {
	if (!bot.advStoneActive) return "NULL";
	int64_t left = -1;
	if (bot.advStoneDwellUntil > 0) {
		left = std::max<int64_t>(0, bot.advStoneDwellUntil - OTSYS_TIME());
	}
	return fmt::format("'v1;{};{};{};{};{};{};{};{};{};{}'", bot.advStonePhase, bot.advStoneRouteIdx,
		bot.advStoneIdleAt, bot.advStoneStartTownId, left, bot.advStoneDwellMode, bot.advStoneDwellWeaponId,
		bot.advStoneDwellTarget.x, bot.advStoneDwellTarget.y, bot.advStoneDwellTarget.z);
}

// activateBot, before its island-orphan check. Resumes the saved trip of a bot that is still on the
// island; logs every saved trip it sees: `[ADVSTONE] restart resume|drop`.
bool BotEngine::advTripResume(BotState& bot, const std::shared_ptr<Player>& player, const std::string& text) {
	if (text.empty()) return false; // NULL: no trip
	unsigned phase = 0, idx = 0, idleAt = 0, town = 0, mode = 0, weapon = 0, tx = 0, ty = 0, tz = 0;
	long long left = -1;
	const char* why = nullptr;
	if (std::sscanf(text.c_str(), "v1;%u;%u;%u;%u;%lld;%u;%u;%u;%u;%u", &phase, &idx, &idleAt, &town, &left,
			&mode, &weapon, &tx, &ty, &tz) != 10 || phase > 2 || mode > 2) {
		why = "parse";
	} else if (adventurerStoneRoute_.empty() || idx > adventurerStoneRoute_.size()
			|| idleAt >= adventurerStoneRoute_.size()) {
		why = "route";
	} else if (!g_game().map.towns.getTown(town)) {
		why = "town";
	} else if (!isOnAdvStoneIsland(bot.currentPos)) {
		why = "not_on_island"; // finished (or never reached the island) before its position was saved
	}
	if (why) {
		botlog::debug("[ADVSTONE] restart drop reason={} bot={} trip='{}' pos=({},{},{})", why, bot.name, text,
			bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		return false;
	}
	const int64_t now = OTSYS_TIME();
	bot.advStoneActive = true;
	bot.advStonePhase = static_cast<uint8_t>(phase);
	bot.advStoneRouteIdx = static_cast<uint16_t>(idx);
	bot.advStoneIdleAt = static_cast<uint16_t>(idleAt);
	bot.advStoneStartTownId = town;
	bot.advStoneDwellUntil = left >= 0 ? now + left : 0;
	bot.advStoneDeadline = phase == 2 ? now + 30000 : 0; // phase 1 arms its own on the first tick
	bot.advStoneTrainingActive = false; // the Lua training loop died with the process
	const bool sub = phase <= 1 && mode != 0 && tx > 0;
	bot.advStoneDwellMode = sub ? static_cast<uint8_t>(mode) : 0;
	bot.advStoneDwellWeaponId = sub && mode == 2 ? static_cast<uint16_t>(weapon) : 0;
	bot.advStoneDwellTarget = sub ? Position(static_cast<uint16_t>(tx), static_cast<uint16_t>(ty), static_cast<uint8_t>(tz)) : Position();
	armAdvStoneTripDeadline(bot.guid);
	// The forcefield's MoveEvent reads this to send the bot back to its start town.
	player->addStorageValue(STORAGE_ADVENTURERS_GUILD_STONE, static_cast<int32_t>(town));
	advTripsResumed_++;
	botlog::debug("[ADVSTONE] restart resume bot={} phase={} wp={}/{} idle={} mode={} dwellLeftS={} town={} pos=({},{},{})",
		bot.name, phase, idx, adventurerStoneRoute_.size(), idleAt, bot.advStoneDwellMode, left >= 0 ? left / 1000 : -1,
		town, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	return true;
}

// ============================================================================
// State persistence (save/restore on graceful shutdown/startup)
// ============================================================================

void BotEngine::clearPersistedStates() {
	auto& db = Database::getInstance();
	db.executeQuery("DELETE FROM `bot_state_persistence` WHERE 1 = 1" + botcompat::worldGuidFilter());
	botlog::debug("[BotEngine] clearPersistedStates: table cleared");
}

void BotEngine::saveSingleBotState(const BotState& bot) {
	if (bot.resident) {
		return; // Nothing to resume
	}
	auto& db = Database::getInstance();

	// Resolve name: use live player if available, fall back to cached bot.name
	std::string escapedName;
	auto player = bot.getPlayer();
	if (player) {
		escapedName = db.escapeString(player->getName());
	} else if (!bot.name.empty()) {
		escapedName = db.escapeString(bot.name);
	} else {
		return; // can't save without a name
	}

	uint8_t aiState = static_cast<uint8_t>(bot.state);
	// Normalize transient combat states to IDLE
	if (bot.state == BotAIState::COMBAT || bot.state == BotAIState::PK_ATTACK ||
	    bot.state == BotAIState::FLEEING || bot.state == BotAIState::PARTY) {
		aiState = static_cast<uint8_t>(BotAIState::IDLE);
	}
	// #250: an autonomous-party support is saved as PARTY, not IDLE. The party itself is never
	// persisted, so restoreSingleBotState knows from this that the bot is an orphan standing in its
	// party's spawn, and sends it home instead of leaving it IDLE there.
	if (botSavesAsPartyOrphan(bot)) {
		aiState = static_cast<uint8_t>(BotAIState::PARTY);
	}
	// Inactive bot holding a hunt reservation — save as HUNTING so it can be restored
	if (!bot.active && bot.huntScriptId > 0) {
		aiState = static_cast<uint8_t>(BotAIState::HUNTING);
	}

	std::string huntScriptId = "NULL";
	std::string huntPhase = "NULL";
	std::string waypointIdx = "NULL";
	std::string killCount = "NULL";
	if (aiState == static_cast<uint8_t>(BotAIState::HUNTING)) {
		huntScriptId = std::to_string(bot.huntScriptId);
		huntPhase = std::to_string(static_cast<uint8_t>(bot.huntPhase));
		waypointIdx = std::to_string(bot.huntWaypointIdx);
		killCount = std::to_string(bot.huntKillCount);
	}

	std::string travelDest = "NULL";
	if (bot.state == BotAIState::TRAVELING) {
		travelDest = std::to_string(bot.travelDestTownId);
	}

	const bool advCol = advTripColumn(); // #283
	db.executeQuery(fmt::format(
		"INSERT INTO `bot_state_persistence` "
		"(`guid`, `name`, `ai_state`, `hunt_script_id`, `hunt_phase`, `waypoint_idx`, `kill_count`, `travel_dest_town_id`{}) "
		"VALUES ({},{},{},{},{},{},{},{}{}) "
		"ON DUPLICATE KEY UPDATE {}"
		"`ai_state`=VALUES(`ai_state`), `hunt_script_id`=VALUES(`hunt_script_id`), "
		"`hunt_phase`=VALUES(`hunt_phase`), `waypoint_idx`=VALUES(`waypoint_idx`), "
		"`kill_count`=VALUES(`kill_count`), `travel_dest_town_id`=VALUES(`travel_dest_town_id`), "
		"`saved_at`=CURRENT_TIMESTAMP",
		advCol ? ", `adv_trip`" : "",
		bot.guid, escapedName, aiState,
		huntScriptId, huntPhase, waypointIdx, killCount,
		travelDest, advCol ? "," + advTripEncode(bot) : "",
		advCol ? "`adv_trip`=VALUES(`adv_trip`), " : ""));
}

void BotEngine::restoreSingleBotState(BotState& bot, std::shared_ptr<DBResult> result) {
	int64_t now = OTSYS_TIME();
	uint8_t aiState = result->getNumber<uint8_t>("ai_state");

	if (aiState == static_cast<uint8_t>(BotAIState::HUNTING)) {
		uint32_t scriptId = result->getNumber<uint32_t>("hunt_script_id");

		// Find and validate script
		const HuntScript* script = nullptr;
		for (const auto& s : huntScripts_) {
			if (s.id == scriptId && s.enabled) { script = &s; break; }
		}
		if (!script) {
			castLog(bot, fmt::format("RESTORE: Script {} gone/disabled, staying IDLE", scriptId));
			return;
		}

		// Player spawn-claim (B2): a bot deactivated mid-hunt persists its hunt to
		// bot_state_persistence and is restored here on its next scheduler reactivation
		// (a LIVE path, not just reload). Do not let it re-grab a spawn a player has claimed.
		if (isScriptPlayerClaimed(scriptId, script->spawnGroup)) {
			castLog(bot, fmt::format("RESTORE: Script {} player-claimed, staying IDLE", scriptId));
			return;
		}

		// Allow if unclaimed OR already reserved by THIS bot (our own deactivation reservation)
		auto reservedBy = activeHunts_.find(scriptId);
		if (reservedBy != activeHunts_.end() && reservedBy->second != bot.guid) {
			castLog(bot, fmt::format("RESTORE: Script {} claimed by bot {}, staying IDLE", scriptId, reservedBy->second));
			return;
		}
		// #29: a sibling script over the same physical spawn may be held by another bot.
		if (!script->spawnGroup.empty()) {
			auto sg = activeSpawnGroups_.find(script->spawnGroup);
			if (sg != activeSpawnGroups_.end() && sg->second != bot.guid) {
				castLog(bot, fmt::format("RESTORE: Script {} spawn group {} held by bot {}, staying IDLE", scriptId, script->spawnGroup, sg->second));
				return;
			}
		}

		// Saved waypoint index vs the script as it exists NOW. A waypoint-data edit renumbers a
		// leg, and this index was written against the OLD numbering — so it can point past the
		// end (read downstream as "phase complete", silently skipping content) or, when a leg was
		// reassembled from different segments, at a physically unrelated tile.
		//
		// This runs BEFORE the reservation below on purpose. Bailing out after activeHunts_ /
		// activeSpawnGroups_ are taken would leave the bot IDLE while permanently squatting the
		// spawn — nothing releases a reservation for a bot that never entered HUNTING (compare
		// abortHunt, which always pairs the two). Returning here lands in exactly the same shape
		// as the existing no-saved-state path: activateBot has already cleared hunt state and
		// primed nextRerollTime, so the bot simply picks a fresh hunt in 5-15s.
		const HuntPhase savedPhase = static_cast<HuntPhase>(result->getNumber<uint8_t>("hunt_phase"));
		const uint32_t savedWpIdx = result->getNumber<uint32_t>("waypoint_idx");
		{
			const std::vector<Waypoint>* savedLeg = nullptr;
			switch (savedPhase) {
				case HuntPhase::TRAVEL_TO:  savedLeg = &script->travelToWaypoints; break;
				case HuntPhase::PATROLLING: savedLeg = &script->patrolWaypoints; break;
				// LEAVING may have been walking a recovery route, which has no column in
				// bot_state_persistence — that distinction was already unrecoverable across
				// hibernation. travelFrom is the only leg we can check it against.
				case HuntPhase::LEAVING:    savedLeg = &script->travelFromWaypoints; break;
				default: break; // PREPARING / RESUPPLYING carry no waypoint index
			}
			if (savedLeg && savedWpIdx > savedLeg->size()) {
				castLog(bot, fmt::format(
					"RESTORE: Script {} phase {} saved wp {} exceeds leg size {} (waypoints changed) — staying IDLE",
					scriptId, static_cast<int>(savedPhase), savedWpIdx, savedLeg->size()));
				return;
			}
		}

		// #406: the vocation_mask the hunt pick now applies, applied to a restored hunt too (a bot saved on a
		// wrong-vocation script before the filter existed). Same drop shape as the #392 block below.
		if (!huntVocMaskAllows(script->vocationMask, getBaseVocation(bot.vocationId))) {
			if (auto r = activeHunts_.find(scriptId); r != activeHunts_.end() && r->second == bot.guid) {
				activeHunts_.erase(r);
			}
			if (!script->spawnGroup.empty()) {
				if (auto g = activeSpawnGroups_.find(script->spawnGroup); g != activeSpawnGroups_.end() && g->second == bot.guid) {
					activeSpawnGroups_.erase(g);
				}
			}
			s_vocMask60s.restoreDrop++;
			botlog::debug("[VOC_MASK] restore-drop bot='{}' hunt={} mask={} voc={} -> repick", bot.name, scriptId,
				script->vocationMask, getBaseVocation(bot.vocationId));
			castLog(bot, fmt::format("RESTORE: Script {} vocation_mask {} excludes this vocation, staying IDLE", scriptId,
				script->vocationMask));
			return;
		}

		// #508: the party maps are never persisted, so a restored hunt is always a SOLO hunt -- and a party
		// leader saved on a script it reached only through the party tolerance (Soul War 2500 at level 1384)
		// came back alone on it. The solo pick's level rule applies to a restore too; same drop shape as #406.
		{
			const auto lvPlayer = bot.getPlayer();
			const int32_t lvl = lvPlayer ? static_cast<int32_t>(lvPlayer->getLevel()) : static_cast<int32_t>(bot.cachedLevel);
			if (script->levelMin > 0 && lvl > 0 && lvl < static_cast<int32_t>(script->levelMin)) {
				if (auto r = activeHunts_.find(scriptId); r != activeHunts_.end() && r->second == bot.guid) {
					activeHunts_.erase(r);
				}
				if (!script->spawnGroup.empty()) {
					if (auto g = activeSpawnGroups_.find(script->spawnGroup); g != activeSpawnGroups_.end() && g->second == bot.guid) {
						activeSpawnGroups_.erase(g);
					}
				}
				botlog::debug("[PARTY_GATE] restore-drop bot='{}' hunt={} min={} lvl={} -> repick (solo restore below min_level)",
					bot.name, scriptId, script->levelMin, lvl);
				castLog(bot, fmt::format("RESTORE: Script {} needs level {} solo, staying IDLE", scriptId, script->levelMin));
				return;
			}
		}

		// #392: the #8/#387 can't-hurt filter, which the hunt pick applies, is applied to a restored hunt
		// too. A bot saved on a hunt it can no longer hurt (or one saved before the filter existed: Verstok
		// Ashhammer, a physical-only knight, came back on 1616 Ghost) used to resume it, leaving only the
		// boxed safety net. Dropped like the cases above: before the reservation, plus a release of one this
		// bot already holds (an inactive bot's saved reservation), so the bot re-picks in 5-15 s with the
		// filter. activateBot has equipped the bot by now, so the profile sees its current weapon.
		{
			auto hurtPlayer = bot.getPlayer();
			if (!hurtPlayer) hurtPlayer = getHibernatedBotPlayer(bot.guid);
			if (hurtPlayer && !scriptTargetsHurtable(botHurtProfile(bot, hurtPlayer), *script, false)) {
				if (auto r = activeHunts_.find(scriptId); r != activeHunts_.end() && r->second == bot.guid) {
					activeHunts_.erase(r);
				}
				if (!script->spawnGroup.empty()) {
					if (auto g = activeSpawnGroups_.find(script->spawnGroup); g != activeSpawnGroups_.end() && g->second == bot.guid) {
						activeSpawnGroups_.erase(g);
					}
				}
				s_immuneHunt60s.restoreDrop++;
				const auto weaponItem = hurtPlayer->getWeapon();
				botlog::debug("[IMMUNE_HUNT] restore-drop bot='{}' hunt={} phase={} voc={} lvl={} weapon='{}' -> repick",
					bot.name, scriptId, static_cast<int>(savedPhase), getBaseVocation(bot.vocationId), hurtPlayer->getLevel(),
					weaponItem ? weaponItem->getName() : std::string("fist"));
				castLog(bot, fmt::format("RESTORE: Script {} has a target this bot cannot hurt, staying IDLE", scriptId));
				return;
			}
		}

		// Reserve (or confirm existing reservation)
		activeHunts_[scriptId] = bot.guid;
		if (!script->spawnGroup.empty()) {
			activeSpawnGroups_[script->spawnGroup] = bot.guid;
		}

		// Restore hunt fields
		bot.huntScriptId = scriptId;
		bot.huntTownId = script->townId;
		bot.huntPhase = savedPhase;
		bot.huntWaypointIdx = savedWpIdx;
		bot.huntKillCount = result->getNumber<uint32_t>("kill_count");
		bot.huntStartTime = now;
		// Quests get the quest budget here too. This writer was missed when the quest clock first
		// shipped, so a quest bot that hibernated and woke reverted to the ordinary ~25-minute
		// hunt clock and was cut off mid-walkthrough — on the DOMINANT (hibernated) path.
		bot.huntEndTime = botScriptIsQuest(script)
			? botQuestHuntEndTime(bot.huntStartTime)
			: now + static_cast<int64_t>(uniform_random(g_configManager().getNumber(BOT_HUNT_TIME_MIN_SEC), g_configManager().getNumber(BOT_HUNT_TIME_MAX_SEC))) * 1000LL;
		bot.huntTargetId = 0;
		bot.huntChaseFailCount = 0;
		bot.huntIgnoredMonsters.clear();
		bot.huntWaypointSkipCount = 0;
		bot.huntPatrolCycles = 0;
		bot.huntCooldownUntil = 0;
		bot.state = BotAIState::HUNTING;

		// Sync townId to actual physical position rather than script.townId. The hunt's
		// authoritative town is bot.huntTownId (set above). bot.townId is used for
		// navigation route lookups (findCityRoute) and must match currentPos — otherwise
		// a bot whose virtual-sim position drifted away from the script's town gets stuck
		// loading the wrong city's route on the first walk_to_boat. See §54.5.
		syncTownIdToPos(bot);

		castLog(bot, fmt::format("RESTORE: Hunt script {} phase={} wp={} kills={}",
			scriptId, static_cast<uint8_t>(bot.huntPhase), bot.huntWaypointIdx, bot.huntKillCount));

	} else if (aiState == static_cast<uint8_t>(BotAIState::PARTY)) {
		// #250: saved as an autonomous-party support. The party did not survive the restart, so the
		// bot is an orphan at the party's last position (usually the spawn). Home now -- at boot
		// nobody watches, and the rescue teleport hides it from a watcher anyway.
		castLog(bot, "RESTORE: party lost across restart");
		sendExPartyMemberHome(bot, 0, "restart_orphan");
	} else if (aiState == static_cast<uint8_t>(BotAIState::TRAVELING)) {
		uint32_t destTownId = result->getNumber<uint32_t>("travel_dest_town_id");
		if (destTownId > 0) {
			// #270: the row has the destination only. restoreTravelJourney rebuilds the journey from
			// the bot's position (it used to set walk_to_boat with no docks, and the bot "boarded"
			// where it stood and had its town switched to the destination). Live and virtual both
			// continue from the state it leaves.
			restoreTravelJourney(bot, destTownId);
			castLog(bot, fmt::format("RESTORE: Traveling to town {} ({})", destTownId, bot.travelPhase));
		}
	}
	// All other states: leave at IDLE (activateBot already set this)
}

// #423: a bot Player leaving memory for good (deactivateBot, forceDeactivateBot): activateBot re-loads
// it from the DB, so whatever it traded, looted or bought since its last save was lost in-process.
// Saved when anything changed -- synchronously, as a real player's logout does: the async queue holds
// only a weak_ptr and the caller releases this Player right after. Deactivations are the population
// scheduler's (<= 2 per pass), reclaim-to-inactive and admin commands, not a per-tick path.
void BotEngine::saveBotPlayerOnLeave(const BotState& bot, const std::shared_ptr<Player>& player, bool hibernated,
	const char* site) {
	if (!player) {
		return;
	}
	const BotSaveFp fp = botSaveFingerprint(player);
	const uint8_t dirty = botSaveDirty(bot.guid, fp, /*countSeeded=*/true);
	if (dirty == 0) {
		s_botSave60sDeactClean++;
		return;
	}
	const std::string itemsTag = botSaveItemsTag(bot.guid, fp, dirty); // #434: before the baseline moves
	bool ok = false;
	const uint64_t us = botSaveNow(player, ok);
	if (ok) {
		s_botSavedFp[bot.guid] = fp;
	}
	s_botSave60sDeact++;
	s_botSave60sDeactUsMax = std::max(s_botSave60sDeactUsMax, us);
	botlog::debug("[BOT_SAVE] deactivate bot='{}' site={} why={} hibernated={} ok={} ms={:.1f}{}", bot.name, site,
		botSaveWhy(dirty), hibernated ? 1 : 0, ok ? 1 : 0, us / 1000.0, itemsTag);
}

void BotEngine::equipBotKeepingSaveBase(BotState& bot, bool preserveBackpack) {
	const auto player = bot.getPlayer();
	const bool cleanBefore = player && botSaveDirty(bot.guid, botSaveFingerprint(player)) == 0;
	equipBot(bot, preserveBackpack);
	if (cleanBefore) {
		const BotSaveFp after = botSaveFingerprint(player);
		auto& base = s_botSavedFp[bot.guid];
		if (base.items != after.items || base.itemsAll != after.itemsAll || base.bank != after.bank || base.exp != after.exp) {
			base = after;
			s_botSave60sRebase++;
		}
	}
}

std::string BotEngine::saveBaseCommand(const std::string& args) {
	uint64_t gp = 0;
	const std::string_view prefix = "bank ";
	if (args.rfind(prefix, 0) != 0
	    || std::from_chars(args.data() + prefix.size(), args.data() + args.size(), gp).ec != std::errc {}) {
		return "usage: savebase bank <gp>";
	}
	uint32_t awake = 0, pooled = 0, rebased = 0;
	for (const auto& bot : bots_) {
		if (bot.resident) {
			continue;
		}
		std::shared_ptr<Player> player = bot.getPlayer();
		if (player) {
			awake++;
		} else if (const auto it = hibernationPool_.find(bot.guid); it != hibernationPool_.end() && it->second) {
			player = it->second;
			pooled++;
		} else {
			continue; // not in memory: its row is what the funding SQL wrote, and a load reads that
		}
		player->setBankBalance(gp);
		if (const auto it = s_botSavedFp.find(bot.guid); it != s_botSavedFp.end()) {
			it->second.bank = gp;
			rebased++;
		}
	}
	botlog::debug("[BOT_SAVE] funding bank={} awake={} pooled={} rebased={}", gp, awake, pooled, rebased);
	return fmt::format("savebase bank={} awake={} pooled={} rebased={}", gp, awake, pooled, rebased);
}

// #423: called first thing in saveAllStates (Lua onShutdown, game state SHUTDOWN, before the stock
// saveAll). Synchronous: at shutdown nothing waits on the dispatcher, and the async queue would run
// after the process is gone. Only Players whose persisted state changed since their last known save --
// the hibernate save normally caught them already; what is left is what changed while asleep.
void BotEngine::saveHibernatedPlayersOnShutdown() {
	const uint64_t t0 = botMonoUs();
	uint32_t pooled = 0, saved = 0, failed = 0;
	uint64_t usMax = 0;
	for (const auto& [guid, player] : hibernationPool_) {
		if (!player) {
			continue;
		}
		pooled++;
		const BotSaveFp fp = botSaveFingerprint(player);
		const uint8_t dirty = botSaveDirty(guid, fp);
		if (dirty == 0) {
			continue;
		}
		// The position the #284 shutdown flush writes for it too: where the virtual sim has it.
		if (const auto it = guidToIndex_.find(guid); it != guidToIndex_.end() && bots_[it->second].currentPos.x > 0) {
			player->loginPosition = bots_[it->second].currentPos;
		}
		bool ok = false;
		usMax = std::max(usMax, botSaveNow(player, ok));
		if (ok) {
			s_botSavedFp[guid] = fp;
			saved++;
		} else {
			failed++;
			botlog::error("[BOT_SAVE] shutdown bot='{}' why={} FAILED", player->getName(), botSaveWhy(dirty));
		}
	}
	// Acceptance: failed=0, and after the restart a pooled bot's DB rows match what it held.
	botlog::debug("[BOT_SAVE] shutdown pooled={} saved={} clean={} failed={} ms={:.1f} msMax={:.1f}", pooled, saved,
		pooled - saved - failed, failed, (botMonoUs() - t0) / 1000.0, usMax / 1000.0);
}

void BotEngine::saveAllStates() {
	auto& db = Database::getInstance();

	saveHibernatedPlayersOnShutdown(); // #423

	// Build a multi-row upsert (one query, fast on shutdown).
	// Save: active bots AND inactive bots holding a hunt reservation (spawn stays locked for them).
	std::string values;
	uint32_t savedCount = 0;
	const bool advCol = advTripColumn(); // #283
	uint32_t advTripsSaved = 0;

	for (const auto& bot : bots_) {
		// Skip bots that are both inactive and have no hunt reservation
		if (!bot.active && bot.huntScriptId == 0) continue;
		if (bot.resident) continue; // Nothing to resume

		// Resolve name: live player if available, fall back to cached bot.name
		std::string escapedName;
		auto player = bot.getPlayer();
		if (player) {
			escapedName = db.escapeString(player->getName());
		} else if (!bot.name.empty()) {
			escapedName = db.escapeString(bot.name);
		} else {
			continue; // can't save without a name
		}

		uint8_t aiState = static_cast<uint8_t>(bot.state);
		// Normalize transient combat states to IDLE
		if (bot.state == BotAIState::COMBAT || bot.state == BotAIState::PK_ATTACK ||
		    bot.state == BotAIState::FLEEING || bot.state == BotAIState::PARTY) {
			aiState = static_cast<uint8_t>(BotAIState::IDLE);
		}
		if (botSavesAsPartyOrphan(bot)) { // #250, see saveBotState
			aiState = static_cast<uint8_t>(BotAIState::PARTY);
		}
		// Inactive bot holding a hunt reservation — save as HUNTING for restore
		if (!bot.active && bot.huntScriptId > 0) {
			aiState = static_cast<uint8_t>(BotAIState::HUNTING);
		}

		// Hunt-specific fields
		std::string huntScriptId = "NULL";
		std::string huntPhase = "NULL";
		std::string waypointIdx = "NULL";
		std::string killCount = "NULL";
		if (aiState == static_cast<uint8_t>(BotAIState::HUNTING)) {
			huntScriptId = std::to_string(bot.huntScriptId);
			huntPhase = std::to_string(static_cast<uint8_t>(bot.huntPhase));
			waypointIdx = std::to_string(bot.huntWaypointIdx);
			killCount = std::to_string(bot.huntKillCount);
		}

		// Travel-specific fields
		std::string travelDest = "NULL";
		if (bot.state == BotAIState::TRAVELING) {
			travelDest = std::to_string(bot.travelDestTownId);
		}

		if (!values.empty()) values += ',';
		if (bot.advStoneActive) advTripsSaved++;
		values += fmt::format("({},{},{},{},{},{},{},{}{})",
			bot.guid, escapedName, aiState,
			huntScriptId, huntPhase, waypointIdx, killCount,
			travelDest, advCol ? "," + advTripEncode(bot) : "");
		savedCount++;
	}

	if (savedCount == 0) {
		botlog::debug("[BotEngine] saveAllStates: no bots to save");
		return;
	}

	bool ok = db.executeQuery(
		"INSERT INTO `bot_state_persistence` "
		"(`guid`, `name`, `ai_state`, `hunt_script_id`, `hunt_phase`, `waypoint_idx`, `kill_count`, "
		"`travel_dest_town_id`" + std::string(advCol ? ", `adv_trip`" : "") + ") "
		"VALUES " + values +
		" ON DUPLICATE KEY UPDATE " + (advCol ? "`adv_trip`=VALUES(`adv_trip`), " : "") +
		"`ai_state`=VALUES(`ai_state`), `hunt_script_id`=VALUES(`hunt_script_id`), "
		"`hunt_phase`=VALUES(`hunt_phase`), `waypoint_idx`=VALUES(`waypoint_idx`), "
		"`kill_count`=VALUES(`kill_count`), `travel_dest_town_id`=VALUES(`travel_dest_town_id`), "
		"`saved_at`=CURRENT_TIMESTAMP"
	);

	// #270/#253: the saved states above describe where the virtual sim has taken each hibernated bot,
	// and a hibernated Player is not in the world, so the shutdown save never writes its position.
	// #284: through the same FIFO worker as the periodic flush and waited for, so a flush still queued
	// lands BEFORE these rows. (A direct query on the main connection could be overtaken by one.)
	{
		const int64_t t0 = botMonoMs();
		std::vector<BotPositionStore::Row> rows = hibernatedPositionRows(bots_);
		const bool posOk = g_botPositionStore().flushAndWait(rows, POSITION_FLUSH_SHUTDOWN_WAIT_MS);
		botlog::debug("[POS_FLUSH] shutdown rows={} ms={} {}", rows.size(), botMonoMs() - t0, posOk ? "ok" : "FAILED");
	}
	// Acceptance (#283): after the restart `[ADVSTONE] restart resumed=` equals this and orphan=0.
	botlog::debug("[ADVSTONE] shutdown saved={} column={}", advCol ? advTripsSaved : 0, advCol ? 1 : 0);

	if (ok) {
		botlog::info("[BotEngine] saveAllStates: saved {} bot states", savedCount);
		// Garbage-collect rows nothing will restore any more (#47 review).
		db.executeQuery(fmt::format("DELETE FROM `bot_state_persistence` WHERE NOT ({}){}", BOT_PERSIST_FRESH_SQL, botcompat::worldGuidFilter()));
	} else {
		botlog::error("[BotEngine] saveAllStates: DB query failed");
	}
}

void BotEngine::restoreAllStates() {
	// #377 item 3: the Adventurer's Stone totals print on EVERY exit. The trips are resumed by activateBot
	// (#283), which also applies and deletes its own row, so the SELECT below often finds none left (2 of 3
	// round-1 boots) and the early return skipped the line the #283 acceptance reads. A local guard keeps
	// the line last, after "restored N bot states", as before.
	struct AdvStoneTotalsLine {
		const BotEngine* engine;
		~AdvStoneTotalsLine() {
			botlog::debug("[ADVSTONE] restart resumed={} orphan={}", engine->advTripsResumed_, engine->advTripsOrphaned_);
		}
	} const advStoneTotalsLine { this };
	auto& db = Database::getInstance();
	// Stale rows (bots outside earlier populations, a crash long ago) are dropped, not
	// restored (#47 review); fresh rows of bots not loaded this boot are kept (#47).
	// #364 A: on the bot DB worker, not the dispatcher; the SELECT below filters stale rows itself.
	g_botDatabaseTasks().execute(fmt::format("DELETE FROM `bot_state_persistence` WHERE NOT ({}){}", BOT_PERSIST_FRESH_SQL, botcompat::worldGuidFilter()));
	auto result = db.storeQuery(fmt::format(
		"SELECT `guid`, `ai_state`, `hunt_script_id`, `hunt_phase`, `waypoint_idx`, `kill_count`, "
		"`travel_dest_town_id`, UNIX_TIMESTAMP(`saved_at`) AS `saved_ts` FROM `bot_state_persistence` WHERE {}{}",
		BOT_PERSIST_FRESH_SQL, botcompat::worldGuidFilter()));

	if (!result) {
		botlog::info("[BotEngine] restoreAllStates: restored {} bot states", persistRowAppliedByActivate_.size());
		// #386 (#364 A): activation may already have applied (and queued the DELETE of) every row; the
		// summary line must still print, or a boot with 0 rows left reads like a boot with no restore at all.
		botlog::debug("[BotEngine] restoreAllStates: applied once each: via activateBot={} here=0",
			persistRowAppliedByActivate_.size());
		return;
	}

	uint32_t restoredCount = 0;
	uint32_t restoredViaActivate = 0; // #364 A: of restoredCount, applied once by activateBot
	std::string hereGuids; // #364 A: rows applied by this loop; activateBot deletes the rows it applied
	int64_t hereMaxSavedTs = 0;

	do {
		uint32_t guid = result->getNumber<uint32_t>("guid");
		auto it = guidToIndex_.find(guid);
		if (it == guidToIndex_.end()) continue; // bot not loaded

		auto& bot = bots_[it->second];

		// Activate bot (equip, cast broadcasting, spells)
		// #364 A: activateBot reads this same row, restores it and queues its DELETE on the bot DB
		// worker; applying our copy as well restored the bot TWICE. That holds both for a bot activated
		// right here and for one the scheduler activated moments before this read, whose DELETE was
		// still queued (round-1 test: 11 such bots, 7 double [TRAVEL_RESTORE]). activateBot records the
		// guid when it applied a row, so the copy here only runs when it did not (its query failed).
		if (!bot.active) {
			persistRowAppliedByActivate_.erase(guid);
			activateBot(guid);
			// Re-fetch after activation (no resize risk — bot is already registered)
		}
		const bool restoredByActivate = persistRowAppliedByActivate_.contains(guid);

		auto player = bot.getPlayer();
		if (!player) continue;

		if (!restoredByActivate) {
			// Position is already correct — bots load at their saved loginPosition from loadBotPlayer.
			// No teleport needed; just sync the in-memory position from the live player.
			bot.currentPos = player->getPosition();
			bot.lastPos = bot.currentPos;

			// Restore AI state using shared helper (hunt, travel, or stays IDLE)
			restoreSingleBotState(bot, result);

			// Bot has a restored task — no 1-min activation fallback needed
			bot.activatedAt = 0;

			if (!hereGuids.empty()) hereGuids += ',';
			hereGuids += std::to_string(guid);
			hereMaxSavedTs = std::max(hereMaxSavedTs, result->getNumber<int64_t>("saved_ts"));
		} else {
			restoredViaActivate++;
		}
		restoredCount++;
	} while (result->next());
	// #364 A: each restored bot is applied ONCE; here= > 0 only when activateBot could not restore.
	botlog::debug("[BotEngine] restoreAllStates: applied once each: via activateBot={} here={}",
		restoredViaActivate, restoredCount - restoredViaActivate);

	// Smaller startup populations must retain tasks belonging to unloaded bots.
	// #364 A: on the bot DB worker (the synchronous DELETE stalled the dispatcher 2.55 s at boot, behind
	// activateBot's queued DELETEs). Rows saved after this read (a scheduler deactivation saves
	// synchronously) are newer than hereMaxSavedTs and are kept.
	if (!hereGuids.empty()) {
		g_botDatabaseTasks().execute(fmt::format(
			"DELETE FROM `bot_state_persistence` WHERE `guid` IN ({}) AND `saved_at` <= FROM_UNIXTIME({})",
			hereGuids, hereMaxSavedTs)); // no callback: engine code would not survive a /cavebot reload
	}

	// Most rows are applied by activateBot, many of them before this function ran: count all of them.
	botlog::info("[BotEngine] restoreAllStates: restored {} bot states",
		persistRowAppliedByActivate_.size() + restoredCount - restoredViaActivate);
	// [ADVSTONE] restart resumed= ... is logged by advStoneTotalsLine (top of this function) on return.
}

// ============================================================================
// Shared library factory functions — called by BotEngineLoader via dlsym
// ============================================================================

// Generated at build time (cmake/BotEngineAbiTag.cmake); the loader compares it (#58).
#include "bot_engine_abi_tag.hpp"

extern "C" {
	// The loader finds this marker in the .so FILE BYTES before dlopen (#58 review), so a
	// mismatched library is refused before any of its initialisers run and before a
	// reload tears down the running engine. An exported definition with external linkage is
	// always emitted (botEngineAbiTag also reads it); visibility must sit on the FIRST
	// declaration, GCC ignores it on a redeclaration.
	BOT_PLATFORM_EXPORT extern const char botEngineAbiMarker[]; // bot_platform.hpp
	const char botEngineAbiMarker[] = BOT_ENGINE_ABI_MARKER;

	const char* botEngineAbiTag() {
		return botEngineAbiMarker + (sizeof(BOT_ENGINE_ABI_MARKER_PREFIX) - 1);
	}

	IBotEngine* createBotEngine() {
		// A fresh engine starts with an empty s_probeBots, but the probe flag itself lives on
		// the Player, which SURVIVES a reload. Clearing it is therefore registerBot's job, not
		// the factory's -- see the setSyntheticCastViewers(0) there.
		g_botPositionStore().reset(); // #284: the new engine starts with no bot hibernated
		return new BotEngine();
	}

	void destroyBotEngine(IBotEngine* engine) {
		delete engine;
	}
}




