/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019-2024 OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

// Boss raids: about 38 bots do the warzones once a day as one group. Two plans: warzones 1, 2 and 3 (Bigfoot's Burden),
// and warzones 4, 5 and 6 (Dangerous Depths), which begin in a hub behind Kazordoon.
//
// Who decides what: bot_bosscore.hpp (no game headers) holds the director and
// the strategies of every role for every boss; bot_bosswarzones.hpp and bot_bossdeep.hpp hold the places. This file is the
// hands and eyes:
//   raidTick   once per engine tick: the daily schedule, the call, the wakes at the entrances, and every 250 ms one
//              snapshot of the raid -> Raid::step -> one order per member
//   tickRaid   per bot, in processBot right after handleFloorChange: carries its order out (walk / help / hit)
//
// Ownership: outside the Gnomebase a member is an ordinary bot that walks somewhere (it defends itself, may travel by boat
// and may sleep, then a timer covers the way). From the Gnomebase on (Stage::INSIDE) this file owns its tick: it stays
// IDLE and never fights, flees or rolls a task on its own. `ownedByRun` is what the rest of the engine asks.
// One way out: RaidOps::release. Nothing survives a restart: the sweep sends home whoever stands in there without a raid.
//
// The core's quest scripts (data-global/scripts/quests/bigfoot_burden, dangerous_depth) are used as they are: the bots get the
// storages and the teleport crystals the pads ask for, and step on the same pads as players.
//
// Telemetry: `[RAID] ...`; `/cavebot raid` prints the state.

#include "creatures/players/bot/bot_engine_impl.hpp"
#include "creatures/players/bot/bot_bosswarzones.hpp"
#include "creatures/players/bot/bot_bossdeep.hpp"
#include "creatures/players/bot/bot_crowdcore.hpp"
#include "kv/kv.hpp"
#include "lua/scripts/lua_environment.hpp"

namespace {
	namespace bb = botboss;
	namespace wz = botboss::wz;
	namespace dp = botboss::deep;
	using bb::Aid;
	using bb::Go;
	using bb::Hit;
	using bb::Phase;
	using bb::Pt;
	using bb::Region;

	// what the pads, portals and chests of the quest ask for (movements_*.lua)
	constexpr uint32_t ST_QUESTLINE = 43851, ST_QUEST_DONE = 43854, ST_RANK = 43863, ST_WZ_STATUS = 43889, ST_WZ_ACCESS = 43890, ST_WZ_REWARD = 43893;
	constexpr uint16_t TELEPORT_CRYSTAL = 16167, PORTAL_ITEM = 1949, WALL_FIRST = 16169, WALL_LAST = 16171;
	constexpr int32_t GS_CRYSTAL = 96974, GS_VERSPEROTH = 43901; // global storages (a Lua table)
	// Dangerous Depths, in the order warzone 4, 5, 6
	constexpr uint32_t ST_PUMP[] = { 45903, 45901, 45899 }, ST_ENTER_UNTIL[] = { 45904, 45902, 45900 };
	constexpr uint32_t ST_CRYSTAL_UNTIL[][2] = { { 45919, 45918 }, { 45911, 45913 }, { 45906, 45906 } }; // the crystals of Encounter::mines
	constexpr int32_t GS_GEODE[] = { 45932, 45931, 45930 };
	constexpr uint16_t PIECE = 27509, SPLINTER = 20131, GEODE = 27510, EXIT_OPEN = 22761, AID_CRYSTAL_FIRST = 57350, AID_CRYSTAL_LAST = 57367;
	constexpr int32_t SHIELD_MIN_HP = 1600; // the hardest single strike of these bosses is 1500

	constexpr int64_t STEP_MS = 250, WAKE_GAP_MS = 1000, SEEN_WAIT_MS = 60'000, FIGHT_WAIT_MS = 90'000, STUCK_MS = 60'000;
	constexpr int64_t RETRY_MS = 30 * 60'000, SWEEP_MS = 60'000;
	constexpr int64_t SETTLE_MS = 2 * 60'000; // after the start of the server, until the bots are there
	constexpr int32_t MAX_ATTEMPTS = 3;
	constexpr int32_t PATHS_PER_TICK = 6; // 38 searches in one tick took 88 ms
	constexpr int64_t PAD_GAP_MS = 180, RUSH_GAP_MS = 60; // the portal of the geode closes after eight seconds
	constexpr int64_t REST_MS = 10 * 60'000; // between two raids of a day
	constexpr int64_t BODIES_MS = 750;
	constexpr size_t BODIES_MAX = 200;
	// what is in the three reward chests (actions_rewards.lua); crystal coins and tokens stay
	constexpr uint16_t REWARDS[] = { 16102, 16108, 16113, 16114, 16119, 16120, 16121, 16229, 16230, 16231, 16233, 16234, 16235, 16237, 16238, 16239, 15276 };

	inline Pt toPt(const Position &p) {
		return { p.x, p.y, p.z };
	}
	inline Position toPos(Pt p) {
		return Position(static_cast<uint16_t>(p.x), static_cast<uint16_t>(p.y), static_cast<uint8_t>(p.z));
	}

	/** One raid of the day. */
	struct Plan {
		const char* key; // for the command
		const char* name;
		const bb::Hub* hub;
		int32_t first; // the number of its first warzone
		bool deep;
		int32_t crystals; // teleport crystals for the way there and back
		ConfigKey_t time, minLevel, tankLevel, efficiency;
	};
	const std::array<Plan, 2> PLANS { {
		{ "warzones", "warzones 1-3", &wz::HUB, 1, false, 2, BOT_WARZONE_TIME, BOT_WARZONE_MIN_LEVEL, BOT_WARZONE_TANK_MIN_LEVEL, BOT_WARZONE_EFFICIENCY_PCT },
		{ "deep", "warzones 4-6", &dp::HUB, 4, true, 4, BOT_DEEP_WARZONE_TIME, BOT_DEEP_WARZONE_MIN_LEVEL, BOT_DEEP_WARZONE_TANK_MIN_LEVEL, BOT_DEEP_WARZONE_EFFICIENCY_PCT },
	} };

	enum class Stage : uint8_t { ASLEEP, // on its way, a timer
		                         JOURNEY, // on its way, awake
		                         INSIDE }; // from the Gnomebase on
	struct RaidMember {
		uint32_t guid = 0;
		bb::Role role = bb::Role::MAGE;
		const wz::Entrance* gate = nullptr;
		uint32_t homeTown = 0;
		Stage stage = Stage::ASLEEP;
		int64_t arriveAt = 0; // asleep: it wakes at the entrance then
		int64_t seenSince = 0; // somebody looks at the place where it would wake
		int64_t fightSince = 0;
		int64_t nextLegMs = 0;
		int32_t wakeTries = 0, walkTries = 0, travelTries = 0, padTries = 0;
		bool ready = false; // storages, crystals, modes
		// carrying orders out
		Pt goal;
		int32_t slack = 0;
		int64_t nextPathMs = 0, stepMs = 0, useMs = 0, asideMs = 0;
		int32_t pathFails = 0;
		Pt stillAt;
		int64_t stillSince = 0;
		bool oneStep = false; // the queued step comes from the crowd rules
		// its own rhythm: nobody reacts and strikes at the same moment as the one beside it
		int32_t tempoMs = 0;
		uint32_t hitFoe = 0;
		int64_t reactAt = 0, strikeAt = 0, struckAt = 0, aidAt = 0;
		bool bodySeen = false; // a body lies beside it, opened at bodyAt
		int64_t bodyAt = 0;
		std::array<uint8_t, 8> chestTries {};
		std::array<uint8_t, 6> mineTries {}; // two crystals per warzone
		bool rush = false;
		std::string told; // last line in the cast
		int64_t toldMs = 0;
	};
	struct RaidRun {
		const Plan* plan = &PLANS[0];
		bb::Raid raid;
		std::map<uint32_t, RaidMember> members;
		std::vector<Pt> pads; // whatever carries a member away: walked round
		std::array<int64_t, std::size(dp::HOLES) + std::size(dp::PIPES)> signs {}; // since when each sign of danger is up
		int32_t mined = 0, splinters = 0, fed = 0;
		int32_t efficiency = botefficiency::FULL;
		uint64_t lostBefore = 0; // turns let pass in earlier raids
		// Bodies with loot the group may open. The server forgets after ten seconds whose they are; this list does not.
		std::vector<std::weak_ptr<Container>> bodies;
		int32_t bodiesSeen = 0, bodiesOpened = 0;
		int64_t bodiesMs = 0;
		std::string why;
		int64_t startMs = 0, nextStepMs = 0, nextWakeMs = 0;
		int32_t called = 0, arrived = 0, deaths = 0, stuck = 0, padFails = 0, lateLost = 0;
		int32_t rewards = 0; // chests opened
		uint32_t bossId = 0;
		int32_t bossWz = -1;
		bool bossDead = false, counted = false;
		std::array<int32_t, 3> diedIn {};
		std::map<std::string, int32_t> left; // how members left
		uint64_t steps = 0, stepUs = 0, stepMaxUs = 0, execUs = 0;
		int32_t paths = 0; // path searches in this engine tick
		bb::Crowd crowd;
		uint64_t strikes = 0;
		std::map<int64_t, int32_t> strikeSlots; // strikes at the boss per tenth of a second
		std::map<std::pair<int32_t, int32_t>, int64_t> padMs; // when the last member stepped onto it
		// how the group looks: standing on somebody's tile, close to the main tank, hitting something (on the march, with monsters there)
		struct Looks {
			int64_t steps = 0, members = 0, stacked = 0, shared = 0, close = 0, fightMembers = 0, hitting = 0;
		} looks, looks30;
		int64_t nextLineMs = 0;
	};
	std::unique_ptr<RaidRun> s_run;

	struct RaidWorld {
		bool on = true; // runtime switch, the config switch comes on top
		int64_t bootMs = 0, startAt = 0, nextLookMs = 0, nextSweepMs = 0;
		struct Day {
			bb::DailyBell bell;
			bool due = false; // its time has come today and it has not been done yet
			int64_t retryAt = 0;
			int32_t attempts = 0;
			std::string told; // the time of config.lua that is in the log
		};
		std::array<Day, PLANS.size()> days;
		int32_t runs = 0;
		uint64_t swept = 0;
		std::string lastResult = "none since the start";
		uint32_t trace = 0; // a guid whose every order is logged
	};
	RaidWorld s_w;

	/** A value of the Lua table behind Game.getStorageValue (-1 = not set). */
	int32_t luaGlobal(int32_t key) {
		lua_State* L = g_luaEnvironment().getLuaState();
		if (!L) {
			return -1;
		}
		int32_t v = -1;
		lua_getglobal(L, "globalStorageTable");
		if (lua_istable(L, -1)) {
			lua_rawgeti(L, -1, key);
			if (lua_isnumber(L, -1)) {
				v = static_cast<int32_t>(lua_tonumber(L, -1));
			}
			lua_pop(L, 1);
		}
		lua_pop(L, 1);
		return v;
	}

	/** The boss room is still shut after somebody else's fight (data-global/lib/quests/bigfoot_burden.lua). */
	bool roomLocked(const char* boss) {
		lua_State* L = g_luaEnvironment().getLuaState();
		if (!L) {
			return false;
		}
		bool locked = false;
		lua_getglobal(L, "warzoneConfig");
		if (lua_istable(L, -1)) {
			lua_pushnil(L);
			while (lua_next(L, -2) != 0) {
				if (lua_istable(L, -1)) {
					lua_getfield(L, -1, "boss");
					const bool mine = lua_isstring(L, -1) && std::string_view(lua_tostring(L, -1)) == boss;
					lua_pop(L, 1);
					if (mine) {
						lua_getfield(L, -1, "locked");
						locked = lua_toboolean(L, -1) != 0;
						lua_pop(L, 1);
					}
				}
				lua_pop(L, 1); // the value; the key stays for lua_next
			}
		}
		lua_pop(L, 1);
		return locked;
	}

	std::shared_ptr<Item> itemOn(Pt p, uint16_t first, uint16_t last) {
		const auto tile = g_game().map.getTile(toPos(p));
		if (!tile) {
			return nullptr;
		}
		if (const auto* items = tile->getItemList()) {
			for (const auto &it : *items) {
				if (it && it->getID() >= first && it->getID() <= last) {
					return it;
				}
			}
		}
		return nullptr;
	}
	/** What a script listens to on a tile: the item with a unique id, or a crystal of the Dangerous Depths. */
	std::shared_ptr<Item> scriptedItemOn(Pt p) {
		const auto tile = g_game().map.getTile(toPos(p));
		if (!tile) {
			return nullptr;
		}
		if (const auto* items = tile->getItemList()) {
			for (const auto &it : *items) {
				if (!it) {
					continue;
				}
				const auto aid = it->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID);
				if (it->hasAttribute(ItemAttribute_t::UNIQUEID) || (aid >= AID_CRYSTAL_FIRST && aid <= AID_CRYSTAL_LAST)) {
					return it;
				}
			}
		}
		return nullptr;
	}
	int32_t itemsOn(Pt p, uint16_t id) {
		const auto tile = g_game().map.getTile(toPos(p));
		const auto* items = tile ? tile->getItemList() : nullptr;
		return items ? static_cast<int32_t>(std::count_if(items->begin(), items->end(), [&](const auto &it) { return it && it->getID() == id; })) : 0;
	}
	int32_t carried(const std::shared_ptr<Player> &player, uint16_t id) {
		return static_cast<int32_t>(static_cast<const Cylinder &>(*player).getItemTypeCount(id));
	}
	bool freeGround(Pt p) {
		if (s_run && std::find(s_run->pads.begin(), s_run->pads.end(), p) != s_run->pads.end()) {
			return false;
		}
		const auto tile = g_game().map.getTile(toPos(p));
		return tile && tile->getGround() && !tile->hasFlag(TILESTATE_BLOCKSOLID) && !tile->hasFlag(TILESTATE_TELEPORT) && !tile->hasFlag(TILESTATE_FLOORCHANGE);
	}

	bool spellReady(const std::shared_ptr<Player> &player, const char* words) {
		const auto sp = g_spells().getInstantSpell(words);
		return sp && player->getLevel() >= sp->getLevel() && !player->hasCondition(CONDITION_SPELLCOOLDOWN, sp->getSpellId())
			&& !player->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, sp->getGroup()) && player->getMana() >= sp->getManaCost(player);
	}
	bool say(const std::shared_ptr<Player> &player, std::string words) {
		if (botSaySpell(player, words) != TALKACTION_BREAK) {
			return false;
		}
		player->saySpell(TALKTYPE_SAY, words, false);
		return true;
	}

	bb::FoeKind kindOf(const std::string &lower) {
		static const std::unordered_map<std::string_view, bb::FoeKind> DEEP {
			{ "the baron from below", bb::FoeKind::BOSS }, { "the hungry baron from below", bb::FoeKind::BOSS }, { "the count of the core", bb::FoeKind::BOSS },
			{ "the duke of the depths", bb::FoeKind::BOSS }, { "the fire empowered duke", bb::FoeKind::BOSS }, { "organic matter", bb::FoeKind::MATTER },
			{ "aggressive matter", bb::FoeKind::AGGRESSIVE }, { "aggressive lava", bb::FoeKind::LAVA }, { "snail slime", bb::FoeKind::SLIME },
			{ "ember beast", bb::FoeKind::BEAST }, { "fiery heart", bb::FoeKind::HEART }, { "fiery blood", bb::FoeKind::BLOOD },
		};
		if (lower == "deathstrike" || lower == "gnomevil" || lower == "abyssador") {
			return bb::FoeKind::BOSS;
		}
		if (lower == "infected weeper") {
			return bb::FoeKind::WEEPER;
		}
		if (lower == "parasite") {
			return bb::FoeKind::PARASITE;
		}
		if (lower == "versperoth") {
			return bb::FoeKind::VERSPEROTH;
		}
		if (lower == "minion of versperoth") {
			return bb::FoeKind::MINION;
		}
		const auto it = DEEP.find(lower);
		return it != DEEP.end() ? it->second : bb::FoeKind::MOB;
	}
	/** For ten or more seconds nothing hurts it, and some of what is thrown at it heals it. */
	bool isImmuneNow(const std::string &lower) {
		return lower == "the hungry baron from below" || lower == "the fire empowered duke";
	}

	int64_t realNow() {
		return static_cast<int64_t>(std::time(nullptr));
	}
} // namespace

/** The hands of the raid: a friend of BotEngine, so its helpers need no declaration in the engine's header. */
struct RaidOps {
	static RaidMember* member(uint32_t guid) {
		if (!s_run) {
			return nullptr;
		}
		const auto it = s_run->members.find(guid);
		return it != s_run->members.end() ? &it->second : nullptr;
	}
	static bb::Where where(Pt p) {
		return bb::whereIs(s_run->raid.hub, p);
	}
	/** In a place where nobody is without a raid. */
	static bool inThere(Pt p) {
		return std::any_of(PLANS.begin(), PLANS.end(), [&](const Plan &x) { return bb::whereIs(*x.hub, p).region != Region::OUTSIDE && !x.hub->street.has(p); });
	}
	static BotState* botOf(BotEngine &e, uint32_t guid) {
		const auto it = e.guidToIndex_.find(guid);
		return it != e.guidToIndex_.end() ? &e.bots_[it->second] : nullptr;
	}

	// ---- who comes ----------------------------------------------------------------------------
	static const wz::Entrance &gateFor(uint32_t townId, const Position &at) {
		const wz::Entrance* best = nullptr;
		int32_t bestD = 0;
		const auto town = g_game().map.towns.getTown(townId);
		const Position from = town ? town->getTemplePosition() : at;
		for (const auto &g : wz::ENTRANCES) {
			if (g.townId == townId) {
				return g;
			}
			const auto t = g_game().map.towns.getTown(g.townId);
			const Position tp = t ? t->getTemplePosition() : toPos(g.pad);
			const int32_t d = std::max(std::abs(static_cast<int32_t>(tp.x) - from.x), std::abs(static_cast<int32_t>(tp.y) - from.y));
			if (!best || d < bestD) {
				best = &g;
				bestD = d;
			}
		}
		return *best;
	}
	/** nullptr = it can come. */
	static const char* busy(BotEngine &e, BotState &b) {
		if (!b.active || b.resident || b.isQuestBot) {
			return "not_online";
		}
		if (b.deathPauseUntil > 0 || b.aiPaused || e.s_debugPinned.count(b.guid)) {
			return "held";
		}
		if (b.state != BotAIState::IDLE && b.state != BotAIState::DWELLING && b.state != BotAIState::HUNTING && b.state != BotAIState::TRAVELING) {
			return "fighting";
		}
		if (b.partyHuntId > 0 || s_botToPartyHunt.count(b.guid) || s_partyLeaderId.count(b.guid) || s_rvMember.count(b.guid)) {
			return "party";
		}
		if (b.advStoneActive || e.isFishing(b.guid) || e.isHouseVisiting(b.guid) || e.isShrineVisiting(b.guid) || e.ownedByRun(b.guid) || s_gangByGuid.count(b.guid)
		    || isSparring(b.guid) || e.assistAllies_.count(b.guid) || e.tradeHoldsBot(b.guid) || e.bedSleepers_.count(b.guid) || e.bedLogouts_.count(b.guid)
		    || s_reclaimToInactive.count(b.guid) || e.s_roam.count(b.guid)) {
			return "errand";
		}
		if (b.fcState != FloorChangeState::NONE) {
			return "stairs";
		}
		if (const auto p = b.hibernated ? nullptr : b.getPlayer()) {
			if (p->isRemoved() || p->getHealth() <= 0) {
				return "dead";
			}
			if (p->isPzLocked() || p->getSkull() >= SKULL_WHITE) {
				return "skull";
			}
			if (e.wouldBeSeenByAnchor(b.currentPos, 0)) {
				return "watched"; // it would drop what it is doing in front of somebody
			}
		}
		return nullptr;
	}

	struct Pick {
		uint32_t guid = 0;
		bb::Role role = bb::Role::MAGE;
		int32_t level = 0;
	};
	/** `weakest`: the lowest levels that are allowed, to test the limits of config.lua. */
	/** The bosses of the Dangerous Depths can be fought once in ten hours (Player:setBossCooldown). */
	static bool rested(const Plan &plan, uint32_t guid, bool forget) {
		if (!plan.deep) {
			return true;
		}
		const auto kv = g_kv().scoped("player")->scoped(fmt::format("{}", guid));
		for (const auto &x : plan.hub->encounters) {
			const auto type = g_monsters().getMonsterType(x.boss);
			const std::string key = fmt::format("boss.cooldown.{}", type ? type->info.raceid : 0);
			const auto v = kv->get(key);
			if (v && static_cast<int64_t>(v->getNumber()) > realNow()) {
				if (!forget) {
					return false;
				}
				kv->set(key, 0);
			}
		}
		return true;
	}
	static std::vector<Pick> choose(BotEngine &e, const Plan &plan, int32_t want, int32_t minLevel, int32_t tankLevel, bool weakest, bool again, std::map<std::string, int32_t> &why) {
		struct Cand {
			uint32_t guid;
			int32_t level, tier;
		};
		std::map<uint8_t, std::vector<Cand>> pool; // by base vocation
		e.refreshAnchorsIfStale(100);
		for (auto &b : e.bots_) {
			if (static_cast<int32_t>(b.cachedLevel) < minLevel) {
				continue;
			}
			if (const char* w = busy(e, b)) {
				why[w]++;
				continue;
			}
			// Free ones first, hunters only when there are not enough; a sleeping bot does not have to stop anything in the world.
			const int32_t tier = b.state == BotAIState::HUNTING ? 2 : b.state == BotAIState::TRAVELING ? 1
			                                                                                           : 0;
			pool[e.getBaseVocation(b.vocationId)].push_back({ b.guid, static_cast<int32_t>(b.cachedLevel), tier });
		}
		for (auto &[voc, v] : pool) {
			for (size_t i = v.size(); i > 1; --i) {
				std::swap(v[i - 1], v[static_cast<size_t>(uniform_random(0, static_cast<int32_t>(i) - 1))]);
			}
			// The knights stand in front: the strongest of them. The others as they come.
			std::stable_sort(v.begin(), v.end(), [&](const Cand &a, const Cand &c) { return weakest ? a.level < c.level : voc == 4 ? a.level > c.level
				                                                                                                                 : a.tier < c.tier; });
			if (weakest && voc == 4) {
				const auto it = std::find_if(v.begin(), v.end(), [&](const Cand &a) { return a.level >= tankLevel; });
				std::rotate(v.begin(), it, it == v.end() ? it : it + 1); // the main tank first
			}
		}
		std::vector<Pick> out;
		const auto take = [&](uint8_t voc, bb::Role role, int32_t n) {
			auto &v = pool[voc];
			int32_t got = 0;
			while (got < n && !v.empty() && static_cast<int32_t>(out.size()) < want) {
				if (rested(plan, v.front().guid, again)) {
					out.push_back({ v.front().guid, role, v.front().level });
					++got;
				} else {
					why["rests"]++;
				}
				v.erase(v.begin());
			}
			return got;
		};
		if (pool[4].empty() || pool[4].front().level < tankLevel) {
			why["no_main_tank"]++;
			return {};
		}
		const auto c = bb::composition(want);
		if (take(4, bb::Role::TANK, 1) == 0 || out.front().level < tankLevel) {
			why["no_main_tank"]++;
			return {};
		}
		take(4, bb::Role::BLOCKER, c[1]);
		const int32_t monks = take(BOT_BASE_VOC_MONK, bb::Role::MONK, c[2]);
		take(4, bb::Role::BLOCKER, c[2] - monks);
		take(2, bb::Role::HEALER, c[3]);
		const int32_t mages = take(1, bb::Role::MAGE, c[4]);
		const int32_t pallies = take(3, bb::Role::PALADIN, c[5]);
		// Whatever is missing: the other shooters, then more druids (they shoot too).
		take(3, bb::Role::PALADIN, c[4] - mages);
		take(1, bb::Role::MAGE, c[5] - pallies);
		take(2, bb::Role::MAGE, want - static_cast<int32_t>(out.size()));
		return out;
	}

	static int64_t etaMs(const BotState &b, const wz::Entrance &g) {
		if (b.townId == g.townId) {
			const Pt at = toPt(b.currentPos);
			const int32_t d = std::max(std::abs(at.x - g.pad.x), std::abs(at.y - g.pad.y));
			return botevent::virtualEtaMs(std::min(d, 400) + 15 * std::abs(at.z - g.pad.z), 0);
		}
		return botevent::virtualEtaMs(180, 1);
	}
	/** Off whatever it was doing (the recruit's clean-up of roam and trade deliveries). */
	static void freeBot(BotEngine &e, BotState &b, const char* why) {
		e.releasePartyMemberActivity(b, why);
		s_depotLockerRerollTime.erase(b.guid);
		s_depotDwellWalkTarget.erase(b.guid);
		s_depotDwellWalkFails.erase(b.guid);
		s_depotWalkRetries.erase(b.guid);
		clearDepotBlacklist(b.guid);
		s_staleWalkStart.erase(b.guid);
		s_walkTargetTimer.erase(b.guid);
		b.consecutivePOIFails = 0;
		b.pathFailCount = 0;
		e.clearPlannerWalk(b.guid);
	}
	static void call(BotEngine &e, BotState &b, const Pick &p, int64_t now) {
		RaidMember m;
		m.guid = b.guid;
		m.role = p.role;
		m.homeTown = b.townId;
		m.gate = &gateFor(b.townId, b.currentPos);
		freeBot(e, b, "raid");
		if (!b.hibernated) {
			// Nobody looks at it (`busy`): it makes the way asleep, like every bot nobody looks at.
			s_hibernatePath = "raid";
			e.hibernateBot(b.guid);
		}
		if (b.hibernated) {
			m.stage = Stage::ASLEEP;
			m.arriveAt = now + etaMs(b, *m.gate) + uniform_random(0, 60) * 1000;
			b.state = BotAIState::DWELLING;
			b.dwellUntil = now + 2 * 3600 * 1000LL;
		} else {
			m.stage = Stage::JOURNEY;
			b.state = BotAIState::IDLE;
			b.dwellUntil = 0;
			b.activatedAt = 0;
		}
		s_run->members[b.guid] = m;
	}

	static bool start(BotEngine &e, const Plan &plan, const char* why, uint32_t which, int64_t holdMs, std::string &err, bool weakest = false, bool again = false) {
		if (s_run) {
			err = "a raid is already running";
			return false;
		}
		const int64_t now = OTSYS_TIME();
		const int32_t want = std::clamp<int32_t>(static_cast<int32_t>(g_configManager().getNumber(BOT_WARZONE_MAX_BOTS)), 20, 44);
		const int32_t need = std::min<int32_t>(want, static_cast<int32_t>(g_configManager().getNumber(BOT_WARZONE_MIN_BOTS)));
		std::map<std::string, int32_t> no;
		const auto picks = choose(e, plan, want, static_cast<int32_t>(g_configManager().getNumber(plan.minLevel)), static_cast<int32_t>(g_configManager().getNumber(plan.tankLevel)), weakest, again, no);
		std::string noText;
		for (const auto &[w, n] : no) {
			noText += fmt::format(" {}={}", w, n);
		}
		if (static_cast<int32_t>(picks.size()) < need) {
			err = fmt::format("only {} of {} bots can come (not free:{})", picks.size(), need, noText);
			botlog::info("[RAID] no start of {} ({}): {}", plan.name, why, err);
			return false;
		}
		s_run = std::make_unique<RaidRun>();
		s_run->plan = &plan;
		s_run->why = why;
		s_run->startMs = now;
		s_run->efficiency = botefficiency::clamp(g_configManager().getNumber(plan.efficiency));
		s_run->lostBefore = BotEngine::raidTurnsLost();
		bb::Tuning t;
		t.minStart = need;
		t.minStartLate = std::max(16, need - 6);
		t.gatherMs += plan.deep ? 3 * 60'000 : 0; // two more pads
		if (holdMs > 0) { // test: stand in Alpha, then go home
			t.minStart = t.minStartLate = 999;
			t.gatherMs = holdMs;
		}
		s_run->raid.begin(*plan.hub, t, now, which);
		std::map<std::string, int32_t> roles, gates;
		int32_t lo = 0, hi = 0;
		for (const auto &p : picks) {
			if (auto* b = botOf(e, p.guid)) {
				call(e, *b, p, now);
				roles[bb::roleName(p.role)]++;
				gates[s_run->members[p.guid].gate->city]++;
				lo = lo == 0 ? p.level : std::min(lo, p.level);
				hi = std::max(hi, p.level);
			}
		}
		s_run->called = static_cast<int32_t>(s_run->members.size());
		std::string r, g;
		for (const auto &[k, n] : roles) {
			r += fmt::format(" {}={}", k, n);
		}
		for (const auto &[k, n] : gates) {
			g += fmt::format(" {}={}", k, n);
		}
		avoidPads(true);
		botlog::info("[RAID] call of {} ({}): {} bots, main tank '{}' level {}, levels {}-{}, efficiency {}%;{}; from{}", plan.name, why, s_run->called, botOf(e, picks.front().guid)->name, picks.front().level, lo, hi, s_run->efficiency, r, g);
		return true;
	}

	/** Pads and portals are ordinary ground with a script on it: bots walk round them until they mean to step on one. */
	static void avoidPads(bool on) {
		std::vector<Position> v;
		if (on) {
			for (const auto &g : wz::ENTRANCES) {
				v.push_back(toPos(g.pad));
				v.push_back(toPos(g.homePad));
			}
			const bb::Hub &h = s_run->raid.hub;
			v.push_back(toPos(h.alphaExit));
			for (const auto &links : { h.in, h.home }) {
				for (const auto &l : links) {
					v.push_back(toPos(l.through));
				}
			}
			for (const auto &x : h.encounters) {
				for (const Pt p : { x.pad, x.inPad, x.backPad, x.outPad, x.portal, x.roomExit, x.annexExit }) {
					if (p.set()) {
						v.push_back(toPos(p));
					}
				}
			}
			for (const auto &p : v) {
				s_run->pads.push_back(toPt(p));
			}
		}
		botSetRaidAvoidTiles(std::move(v));
	}

	// ---- the way there ------------------------------------------------------------------------
	static void grant(BotState &b, const std::shared_ptr<Player> &player) {
		const auto atLeast = [&](uint32_t key, int32_t v) {
			if (player->getStorageValue(key) < v) {
				player->addStorageValue(key, v);
			}
		};
		atLeast(ST_QUESTLINE, 25);
		atLeast(ST_QUEST_DONE, 1);
		atLeast(ST_RANK, 1440);
		atLeast(ST_WZ_STATUS, 1);
		for (uint32_t i = 0; i < 3; ++i) {
			atLeast(ST_WZ_ACCESS + i, 1);
		}
		// One crystal per use of a pad: there and back.
		const int32_t have = carried(player, TELEPORT_CRYSTAL), need = s_run->plan->crystals;
		if (have < need) {
			const auto item = Item::CreateItem(TELEPORT_CRYSTAL, static_cast<uint16_t>(need - have));
			if (!item || g_game().internalPlayerAddItem(player, item, false) != RETURNVALUE_NOERROR) {
				botlog::debug("[RAID] no room for the teleport crystals: bot='{}' guid={} have={}", b.name, b.guid, have);
			}
		}
	}
	/** Warzones 4-6 let in whoever has broken the lava pump, once; then it is free for eight hours. */
	static void breakPump(const std::shared_ptr<Player> &player, size_t i) {
		if (i < std::size(ST_PUMP) && player->getStorageValue(ST_ENTER_UNTIL[i]) <= realNow()) {
			player->addStorageValue(ST_PUMP[i], 1);
		}
	}
	/** The reward chests ask for five free places in the backpack: the training weapons go into the bag inside it. */
	static void makeRoom(BotState &b, const std::shared_ptr<Player> &player) {
		const auto item = player->getInventoryItem(CONST_SLOT_BACKPACK);
		const auto pack = item ? item->getContainer() : nullptr;
		if (!pack) {
			return;
		}
		std::shared_ptr<Container> bag;
		std::vector<std::shared_ptr<Item>> move;
		for (const auto &it : pack->getItemList()) {
			if (it && it->getContainer() && !bag) {
				bag = it->getContainer();
			} else if (it && std::find(std::begin(kLastingExerciseIds), std::end(kLastingExerciseIds), it->getID()) != std::end(kLastingExerciseIds)) {
				move.push_back(it);
			}
		}
		if (!bag) {
			return;
		}
		int32_t moved = 0;
		for (const auto &it : move) {
			moved += g_game().internalMoveItem(pack, bag, INDEX_WHEREEVER, it, it->getItemCount(), nullptr) == RETURNVALUE_NOERROR ? 1 : 0;
		}
		botlog::debug("[RAID] room for the rewards: bot='{}' guid={} moved={}/{} used={}/{} bag={}/{}", b.name, b.guid, moved, move.size(), pack->size(), pack->capacity(), bag->size(), bag->capacity());
	}
	static void prepare(BotEngine &e, BotState &b, const std::shared_ptr<Player> &player, RaidMember &m) {
		(void)e;
		makeRoom(b, player);
		grant(b, player);
		player->setSecureMode(true); // area spells never hurt another member
		player->setChaseMode(false); // the raid walks it, not the engine's follow
		m.tempoMs = uniform_random(0, 250);
		m.ready = true;
	}
	/** Asleep and there: it appears a few steps from the pad, or in the Gnomebase when somebody keeps standing at the pad. */
	static void wake(BotEngine &e, BotState &b, RaidMember &m, int64_t now) {
		if (!b.hibernated) {
			m.stage = Stage::JOURNEY;
			return;
		}
		Position p = toPos(m.gate->wake);
		e.refreshAnchorsIfStale(100);
		if (e.wouldBeSeenByAnchor(p, WAKE_VISIBLE_MARGIN)) {
			m.seenSince = m.seenSince == 0 ? now : m.seenSince;
			if (now - m.seenSince < SEEN_WAIT_MS) {
				m.arriveAt = now + 5000;
				return;
			}
			p = toPos(wz::BASE_LAND);
		}
		const Position was = b.currentPos, wasLast = b.lastPos;
		e.beginWakeBurst();
		b.currentPos = b.lastPos = p;
		s_proximityWake = false;
		s_forceWakeGuid = b.guid;
		const bool woke = e.wakeBot(b.guid) && !b.hibernated;
		s_forceWakeGuid = 0;
		s_proximityWake = true;
		s_run->nextWakeMs = now + WAKE_GAP_MS;
		const auto player = b.getPlayer();
		if (!woke || !player) {
			b.currentPos = was;
			b.lastPos = wasLast;
			m.arriveAt = now + 10'000;
			if (++m.wakeTries >= 3) {
				release(e, b.guid, "wake_refused");
			}
			return;
		}
		b.state = BotAIState::IDLE;
		b.dwellUntil = 0;
		b.activatedAt = 0;
		b.hasWalkTarget = false;
		b.currentPOI = nullptr;
		b.pendingNavDest.clear();
		b.followingCityRoute = false;
		e.clearPlannerWalk(b.guid);
		if (b.fcState != FloorChangeState::NONE) {
			e.resetFloorChange(b);
		}
		m.stage = Stage::JOURNEY;
		prepare(e, b, player, m);
		botlog::debug("[RAID] wakes at the {} entrance: bot='{}' guid={} at=({},{},{}) wanted=({},{},{})", m.gate->city, b.name, b.guid, b.currentPos.x, b.currentPos.y, b.currentPos.z, p.x, p.y, p.z);
	}

	static void dropWalk(BotEngine &e, BotState &b) {
		b.hasWalkTarget = false;
		b.currentPOI = nullptr;
		b.pendingNavDest.clear();
		b.followingCityRoute = false;
		e.clearPlannerWalk(b.guid);
	}
	/** Outside. True = it owned the tick (the last steps to the pad). */
	static bool journey(BotEngine &e, BotState &b, const std::shared_ptr<Player> &player, RaidMember &m, int64_t now) {
		if (b.state == BotAIState::COMBAT || b.state == BotAIState::FLEEING || b.state == BotAIState::PK_ATTACK) {
			m.fightSince = m.fightSince == 0 ? now : m.fightSince;
			if (now - m.fightSince > FIGHT_WAIT_MS) {
				release(e, b.guid, "fight_on_the_way");
			}
			return false;
		}
		m.fightSince = 0;
		if (b.state == BotAIState::TRAVELING) {
			return false;
		}
		if (!m.ready) {
			prepare(e, b, player, m);
		}
		const Pt here = toPt(b.currentPos), pad = m.gate->pad;
		if (bb::dist(here, pad) <= 10) {
			s_evFastTickUntil[b.guid] = now + 3000; // like inside(): these steps are chosen one by one, and two turns a second made it crawl
			if (b.hasWalkTarget) {
				dropWalk(e, b);
			}
			b.state = BotAIState::IDLE;
			b.nextRerollTime = now + 30'000;
			if (bb::dist(here, pad) > 1) {
				walk(e, b, player, m, pad, 1, now);
				if (m.pathFails < 12) {
					return true;
				}
			} else if (stepOn(e, b, player, m, pad, now)) {
				if (where(toPt(b.currentPos)).region == Region::OUTSIDE && ++m.padTries % 2 == 0) {
					grant(b, player); // the pad asks for a storage or a crystal
				}
			}
			if ((m.padTries >= 4 || m.pathFails >= 12) && toPt(b.currentPos) == here) {
				s_run->padFails++;
				botlog::warn("[RAID] the {} pad does not take bot='{}' guid={} at=({},{},{}) tries={} pathFails={}: put into the Gnomebase", m.gate->city, b.name, b.guid, here.x, here.y, here.z, m.padTries, m.pathFails);
				e.botEngineTeleport("raid_pad", player, toPos(wz::BASE_LAND), true);
				b.currentPos = b.lastPos = player->getPosition();
			}
			return true;
		}
		if (b.hasWalkTarget || now < m.nextLegMs) {
			return false;
		}
		m.nextLegMs = now + 5000;
		if (b.townId != m.gate->townId) {
			if (++m.travelTries > 2) {
				release(e, b.guid, "no_way_to_the_city");
				return false;
			}
			e.startTravel(b, m.gate->townId);
			return false;
		}
		if (++m.walkTries > 4) {
			release(e, b.guid, "no_way_to_the_pad");
			return false;
		}
		const Position goal = toPos(m.gate->wake);
		b.walkTarget = goal;
		b.hasWalkTarget = true;
		b.currentPOI = nullptr;
		b.pendingNavDest.clear();
		b.followingCityRoute = false;
		b.pathFailCount = 0;
		b.state = BotAIState::IDLE;
		e.s_plannerWalk[b.guid] = goal;
		s_walkTargetTimer.erase(b.guid);
		return false;
	}

	// ---- carrying orders out ------------------------------------------------------------------
	static void stopWalk(const std::shared_ptr<Player> &player) {
		BotEngine::raidDropSteps(*player);
	}
	/** One step by the crowd rules (bot_crowdcore.hpp). False: too far or no way through, an ordinary path has to do. */
	static bool crowdStep(BotState &b, const std::shared_ptr<Player> &player, RaidMember &m, Pt here, Pt at, int32_t slack, bool walking, int64_t now) {
		auto &c = s_run->crowd;
		if (walking && m.goal == at && m.slack == slack) {
			return true; // on an ordinary path
		}
		if (c.waitsLong(b.guid, now, 2500)) {
			c.forget(b.guid);
			return false;
		}
		if (!c.has(b.guid, at, here, now)) {
			if (s_run->paths >= PATHS_PER_TICK) {
				return true;
			}
			s_run->paths++;
			if (!c.plan(b.guid, here, at, freeGround, now)) {
				return false;
			}
		}
		if (walking) {
			stopWalk(player);
		}
		m.goal = at;
		m.slack = slack;
		const Pt to = c.next(b.guid, here, [&](Pt p) { return whoIsOn(player, p); }, now, m.rush);
		if (to.set()) {
			m.oneStep = true;
			m.pathFails = 0;
			player->startAutoWalk({ getDirectionTo(toPos(here), toPos(to), false) }, false);
		}
		return true;
	}
	/** For the crowd rules: 0 = nobody, 1 = a member that stays there, 3 = one that walks on, 2 = no way through. */
	static int32_t whoIsOn(const std::shared_ptr<Player> &player, Pt p) {
		const auto tile = g_game().map.getTile(toPos(p));
		const auto* list = tile ? tile->getCreatures() : nullptr;
		int32_t who = 0;
		if (list) {
			for (const auto &c : *list) {
				if (!c || c == player || c->isRemoved()) {
					continue;
				}
				const auto o = c->getPlayer();
				const auto it = o ? s_run->members.find(o->getGUID()) : s_run->members.end();
				if (it == s_run->members.end() || !player->wouldWalkthrough(c)) {
					return 2;
				}
				who = who == 1 || !it->second.goal.set() ? 1 : 3;
			}
		}
		return who;
	}
	static void walk(BotEngine &e, BotState &b, const std::shared_ptr<Player> &player, RaidMember &m, Pt at, int32_t slack, int64_t now) {
		const Pt here = toPt(b.currentPos);
		if (at.z != here.z) {
			return; // an old order: the bot has just gone through a pad
		}
		if (bb::dist(here, at) <= slack) {
			if (m.goal.set()) {
				stopWalk(player);
				m.goal = {};
			}
			m.pathFails = 0;
			return;
		}
		const bool walking = BotEngine::raidWalks(*player);
		if (walking && m.oneStep) {
			return; // the next step is chosen when this one is taken
		}
		if (crowdStep(b, player, m, here, at, slack, walking, now)) {
			return;
		}
		if ((walking && m.goal == at && m.slack == slack) || now < m.nextPathMs) {
			return;
		}
		m.oneStep = false;
		if (s_run->paths >= PATHS_PER_TICK) {
			return; // the others first, it is a tenth of a second
		}
		s_run->paths++;
		stopWalk(player);
		m.goal = at;
		m.slack = slack;
		if (e.goTo(b, toPos(at), slack)) {
			m.pathFails = 0;
			m.nextPathMs = now + 400;
			return;
		}
		m.nextPathMs = now + 700;
		if (++m.pathFails % 4 == 0) {
			s_run->paths += 2;
			e.goToWide(b, toPos(at), std::max(1, slack), "RAID");
		}
	}
	/** One step onto a pad, a portal or the dirt. True = it tried. */
	static bool stepOn(BotEngine &e, BotState &b, const std::shared_ptr<Player> &player, RaidMember &m, Pt at, int64_t now) {
		if (now - m.stepMs < 800) {
			return false;
		}
		int64_t &last = s_run->padMs[{ at.x, at.y }];
		const auto &enc = s_run->raid.enc();
		if (now - last < (enc.mech == bb::Mech::GEODE && at == enc.portal ? RUSH_GAP_MS : PAD_GAP_MS)) {
			return false; // one after the other
		}
		if (s_run->plan->deep && at == enc.inPad) {
			breakPump(player, static_cast<size_t>(s_run->raid.wz));
		}
		last = now;
		m.stepMs = now;
		stopWalk(player);
		m.goal = {};
		s_run->crowd.forget(b.guid);
		const Pt from = toPt(b.currentPos);
		Pt to = at;
		if (from == at) { // it stands on it and nothing happened: off, and on again
			for (const Pt o : bb::RING) {
				const Pt p { at.x + o.x, at.y + o.y, at.z };
				if (freeGround(p)) {
					to = p;
					break;
				}
			}
		}
		g_game().internalMoveCreature(player, getDirectionTo(b.currentPos, toPos(to), false), FLAG_NOLIMIT);
		const Position landed = player->getPosition();
		if (toPt(landed) != from) {
			if (bb::dist(toPt(landed), from) > 1) {
				e.zForgetBotPlanHistory(b.guid, "teleport");
			}
			b.currentPos = b.lastPos = landed;
		}
		return true;
	}
	static void useThere(BotState &b, const std::shared_ptr<Player> &player, RaidMember &m, Pt at, int64_t now) {
		if (now - m.useMs < 2000) {
			return;
		}
		m.useMs = now;
		stopWalk(player);
		m.goal = {};
		const auto item = scriptedItemOn(at);
		const auto tile = g_game().map.getTile(toPos(at));
		std::array<uint32_t, std::size(REWARDS)> had {};
		for (size_t i = 0; i < std::size(REWARDS); ++i) {
			had[i] = static_cast<const Cylinder &>(*player).getItemTypeCount(REWARDS[i]);
		}
		if (item && tile) {
			g_actions().useItem(player, toPos(at), static_cast<uint8_t>(std::clamp(tile->getThingIndex(item), 0, 255)), item, false);
		}
		const auto &enc = s_run->raid.enc();
		for (size_t i = 0; i < enc.mines.size(); ++i) {
			if (enc.mines[i].at == at) {
				m.mineTries[(static_cast<size_t>(s_run->raid.wz) * 2 + i) % m.mineTries.size()]++;
				const int32_t junk = carried(player, SPLINTER);
				if (junk > 0) {
					player->removeItemOfType(SPLINTER, static_cast<uint32_t>(junk), -1, true);
					s_run->splinters++;
				}
				botlog::debug("[RAID] crystal {} at ({},{},{}): bot='{}' guid={} item={} -> {}, has {} pieces", i + 1, at.x, at.y, at.z, b.name, b.guid, item ? item->getID() : 0, junk > 0 ? "a splinter" : "a piece", carried(player, PIECE));
				return;
			}
		}
		for (size_t i = 0; !s_run->plan->deep && i < std::size(wz::ENCOUNTERS); ++i) {
			if (wz::ENCOUNTERS[i].chest == at) {
				m.chestTries[i]++;
				const bool got = player->getStorageValue(ST_WZ_REWARD + static_cast<uint32_t>(i)) != 1;
				if (got) {
					s_run->rewards++;
					// It would be full after two of them. Bots do not keep loot: what came out of the chest is as good as sold.
					for (size_t r = 0; r < std::size(REWARDS); ++r) {
						const uint32_t has = static_cast<const Cylinder &>(*player).getItemTypeCount(REWARDS[r]);
						if (has > had[r]) {
							player->removeItemOfType(REWARDS[r], has - had[r], -1, true);
						}
					}
				}
				const auto pack = player->getInventoryItem(CONST_SLOT_BACKPACK);
				const auto box = pack ? pack->getContainer() : nullptr;
				botlog::debug("[RAID] reward chest {}: bot='{}' guid={} -> {} (backpack {}/{}, free cap {})", i + 1, b.name, b.guid, got ? "taken" : "refused", box ? box->size() : 0, box ? box->capacity() : 0, player->getFreeCapacity() / 100);
				return;
			}
		}
		botlog::debug("[RAID] uses ({},{},{}): bot='{}' guid={} item={}", at.x, at.y, at.z, b.name, b.guid, item ? item->getID() : 0);
	}
	static void stopHit(BotState &b, const std::shared_ptr<Player> &player) {
		if (player->getAttackedCreature()) {
			player->setAttackedCreature(nullptr);
			player->setFollowCreature(nullptr);
		}
		b.huntTargetId = 0;
	}
	/**
	 * Its own rhythm: a moment until it reacts to a new target (the tank first), then a pause of its own between two strikes,
	 * now and then a longer one. True: it may strike now.
	 */
	static bool mayStrike(BotState &b, RaidMember &m, uint32_t foe, int64_t now) {
		if (foe != m.hitFoe) {
			m.hitFoe = foe;
			const bool boss = foe == s_run->bossId && foe != 0;
			const bool front = b.guid == s_run->raid.tank;
			m.reactAt = now + (front ? uniform_random(100, 350) : boss ? uniform_random(400, 2200) : uniform_random(80, 600));
		}
		if (b.lastAttackTime != m.struckAt) {
			m.struckAt = b.lastAttackTime;
			m.strikeAt = b.lastAttackTime + 2000 + m.tempoMs + uniform_random(0, 350) + (uniform_random(1, 100) <= 8 ? uniform_random(400, 1200) : 0);
		}
		return now >= m.reactAt && now >= m.strikeAt;
	}
	/** Strikes at the boss, to see whether they come all at once. */
	static void noteStrike(const BotState &b, const RaidMember &m, int64_t now) {
		if (b.lastAttackTime != m.struckAt && s_run->raid.phase == Phase::FIGHT) {
			s_run->strikes++;
			s_run->strikeSlots[now / 100]++;
		}
	}
	static void hit(BotEngine &e, BotState &b, const std::shared_ptr<Player> &player, RaidMember &m, const bb::Order &o, int64_t now) {
		if (o.hit == Hit::NONE) {
			stopHit(b, player);
			return;
		}
		if (o.noArea) {
			s_gangNoAoe.insert(b.guid);
			s_noSplash.insert(b.guid);
		} else {
			s_noSplash.erase(b.guid);
			if (!s_gangByGuid.count(b.guid)) {
				s_gangNoAoe.erase(b.guid);
			}
		}
		if (o.hit == Hit::GROUND) {
			stopHit(b, player);
			if (o.noArea || !mayStrike(b, m, 0, now) || now - b.lastAttackTime < 2000 || o.area.z != b.currentPos.z || !g_game().map.isSightClear(b.currentPos, toPos(o.area), true)) {
				return;
			}
			const uint8_t voc = e.getBaseVocation(b.vocationId);
			if (voc == 4 || voc == BOT_BASE_VOC_MONK) {
				return;
			}
			if (const Position at = toPos(o.area); !e.aoeClipsBystander(b, nullptr, DIRECTION_NORTH, &at, 0, false, "raid").empty()) {
				return;
			}
			for (const auto &rune : e.resolvedAoeRunes_) {
				if (rune.pzLock || (o.noFire && rune.combatType == COMBAT_FIREDAMAGE)) {
					continue;
				}
				const auto item = e.findRuneInBackpack(player, rune.runeId);
				if (item && !e.mayAct(b, botefficiency::Kind::ATTACK)) { // castSpell asks for itself
					return;
				}
				if (item && e.executeRune(b, item, toPos(o.area), nullptr)) {
					return;
				}
			}
			return;
		}
		const auto target = g_game().getCreatureByID(o.foe);
		if (!target || target->isRemoved() || target->getHealth() <= 0 || target->getPosition().z != b.currentPos.z) {
			stopHit(b, player);
			return;
		}
		const bool may = mayStrike(b, m, target->getID(), now);
		if (now < m.reactAt) {
			return;
		}
		if (player->getAttackedCreature() != target) {
			player->setAttackedCreature(target);
		}
		b.huntTargetId = target->getID();
		if (may) {
			s_raidNoFire = o.noFire;
			e.castSpell(b, target);
			s_raidNoFire = false;
			noteStrike(b, m, now);
		}
	}
	static void aid(BotEngine &e, BotState &b, const std::shared_ptr<Player> &player, RaidMember &m, const bb::Order &o, int64_t now) {
		switch (o.aid) {
			case Aid::NONE:
				return;
			case Aid::TAUNT:
				e.tryCastChallenge(b, "RAID");
				return;
			case Aid::HEAL_MANY: // four or more are hurt
				if (now >= m.aidAt && spellReady(player, "exura gran mas res") && e.mayAct(b, botefficiency::Kind::HEAL)) {
					say(player, "exura gran mas res");
					m.aidAt = now + 1000 + uniform_random(0, 400);
				}
				return;
			case Aid::HEAL_ONE: {
				const auto* w = botOf(e, o.aidWho);
				const auto target = w && !w->hibernated ? w->getPlayer() : nullptr;
				if (!target || target->isRemoved() || target->getHealth() <= 0 || target->getMaxHealth() <= 0) {
					return;
				}
				const int32_t pct = static_cast<int32_t>(target->getHealth() * 100 / target->getMaxHealth());
				const Pt a = toPt(player->getPosition()), t = toPt(target->getPosition());
				if (pct >= 95 || bb::dist(a, t) > 7 || !g_game().map.isSightClear(player->getPosition(), target->getPosition(), true)) {
					return;
				}
				if (!spellReady(player, "exura sio") || (pct >= 50 && now < m.aidAt) || !e.mayAct(b, botefficiency::Kind::HEAL)) {
					return;
				}
				if (pct >= 40 || !e.tryNaturesEmbrace(b, target, "raid")) {
					say(player, "exura sio \"" + target->getName() + "\"");
					m.aidAt = now + 1000 + uniform_random(0, 400);
				}
				return;
			}
			case Aid::SHIELD:
				if (now >= m.aidAt && spellReady(player, "utamo vita") && e.mayAct(b, botefficiency::Kind::SHIELD)) {
					say(player, "utamo vita");
					m.aidAt = now + 1000 + uniform_random(0, 400);
				}
				return;
			case Aid::GIVE:
				give(b, player, m, o.aidAt, now);
				return;
			case Aid::FEED:
				feed(b, player, m, now);
				return;
		}
	}
	/** One piece of crystal onto the tile of the one who puts them into the geode. */
	static void give(BotState &b, const std::shared_ptr<Player> &player, RaidMember &m, Pt to, int64_t now) {
		const auto tile = g_game().map.getTile(toPos(to));
		if (now < m.aidAt || !tile || bb::dist(toPt(player->getPosition()), to) > 7 || !g_game().map.isSightClear(player->getPosition(), toPos(to), true)) {
			return;
		}
		m.aidAt = now + 1000 + uniform_random(0, 250);
		const auto piece = g_game().findItemOfType(player, PIECE, true);
		const auto r = piece ? g_game().internalMoveItem(piece->getParent(), tile, INDEX_WHEREEVER, piece, 1, nullptr, 0, player) : RETURNVALUE_NOTPOSSIBLE;
		if (r != RETURNVALUE_NOERROR) {
			botlog::debug("[RAID] cannot throw a piece: bot='{}' guid={} to=({},{},{}) {}", b.name, b.guid, to.x, to.y, to.z, piece ? getReturnMessage(r) : "none");
		}
	}
	/** One piece into the geode: from the ground under its feet, else its own. */
	static void feed(BotState &b, const std::shared_ptr<Player> &player, RaidMember &m, int64_t now) {
		const auto &enc = s_run->raid.enc();
		const auto geode = itemOn(enc.trigger, GEODE, GEODE);
		const auto tile = g_game().map.getTile(toPos(enc.trigger));
		auto piece = itemOn(toPt(player->getPosition()), PIECE, PIECE);
		if (!piece) {
			piece = g_game().findItemOfType(player, PIECE, true);
		}
		if (now < m.aidAt || !geode || !tile || !piece) {
			return;
		}
		m.aidAt = now + 1000; // what the server makes a player wait between two uses
		Position from;
		uint8_t stack = 0;
		g_game().internalGetPosition(piece, from, stack);
		const bool ok = g_actions().useItemEx(player, from, toPos(enc.trigger), static_cast<uint8_t>(std::clamp(tile->getThingIndex(geode), 0, 255)), piece, false);
		s_run->fed += ok ? 1 : 0;
		if (!ok) {
			botlog::debug("[RAID] the geode does not take the piece: bot='{}' guid={}", b.name, b.guid);
		}
	}

	/** Bodies with loot around the main tank and the ones it passed. Seen while they still belong to a member. */
	static void lookForBodies(BotEngine &e, int64_t now) {
		auto &run = *s_run;
		const auto* tank = botOf(e, run.raid.tank);
		const auto player = tank && !tank->hibernated ? tank->getPlayer() : nullptr;
		if (now < run.bodiesMs || !player || !lootCfg_.enable) {
			return;
		}
		run.bodiesMs = now + BODIES_MS;
		std::erase_if(run.bodies, [](const std::weak_ptr<Container> &w) {
			const auto body = w.lock();
			return !body || !body->isCorpse() || !body->hasLootHighlight();
		});
		eachCorpseNear(player->getPosition(), 7, [&](const std::shared_ptr<Container> &body, const Position &) {
			if (run.bodies.size() >= BODIES_MAX || bodyKnown(body) || body->isRewardCorpse() || body->empty() || !body->hasLootHighlight() || !e.lootOwnerIsOurs(player, body->getCorpseOwner())) {
				return;
			}
			run.bodies.emplace_back(body);
			run.bodiesSeen++;
		});
	}
	static bool bodyKnown(const std::shared_ptr<Container> &body) {
		return std::ranges::any_of(s_run->bodies, [&](const std::weak_ptr<Container> &w) { return w.lock() == body; });
	}
	/** Opens the bodies beside it, all in one action like a team hunt does. Nobody stops or leaves its place for one. */
	static void openBodies(BotEngine &e, BotState &b, const std::shared_ptr<Player> &player, RaidMember &m, int64_t now) {
		if (!lootCfg_.enable || s_run->raid.phase == Phase::FIGHT || now < m.bodyAt || BotEngine::realPlayerInParty(player)) {
			return;
		}
		std::shared_ptr<Container> body;
		Position at;
		int32_t beside = 0;
		eachCorpseNear(b.currentPos, 1, [&](const std::shared_ptr<Container> &c, const Position &p) {
			if (!e.botMayOpenCorpse(b, player, c)) {
				return;
			}
			beside += bodyKnown(c) ? 1 : 0; // one that nobody owned any more does not count
			if (!body) {
				body = c;
				at = p;
			}
		});
		if (!body) {
			m.bodySeen = false;
			return;
		}
		if (!m.bodySeen) { // the moment a player needs to see it
			m.bodySeen = true;
			m.bodyAt = now + uniform_random(100, 500);
			return;
		}
		m.bodySeen = false;
		m.bodyAt = now + LOOT_STEP_MS + uniform_random(0, 400);
		e.openNearbyCorpses(b, player, body, at, b.currentPos);
		s_run->bodiesOpened += beside;
	}

	/** The other raid members on its tile. */
	static bool sharesTile(uint32_t guid, Pt here, bool &otherOwnsIt, bool &otherIsFirst) {
		const auto tile = g_game().map.getTile(toPos(here));
		const auto* list = tile ? tile->getCreatures() : nullptr;
		bool any = false;
		otherOwnsIt = otherIsFirst = false;
		if (list) {
			for (const auto &c : *list) {
				const auto o = c ? c->getPlayer() : nullptr;
				if (!o || o->getGUID() == guid || !s_run->members.contains(o->getGUID())) {
					continue;
				}
				any = true;
				const auto it = s_run->raid.orders.find(o->getGUID());
				otherOwnsIt = otherOwnsIt || (it != s_run->raid.orders.end() && it->second.own == here);
				otherIsFirst = otherIsFirst || o->getGUID() < guid;
			}
		}
		return any;
	}
	/** Standing on somebody else's tile: one step aside, onto the free tile closest to where it wants to be. */
	static void stepAside(BotState &b, const std::shared_ptr<Player> &player, RaidMember &m, const bb::Order &o, int64_t now) {
		const Pt here = toPt(player->getPosition());
		if (now < m.asideMs || o.go == Go::THROUGH || o.go == Go::USE || BotEngine::raidWalks(*player) || o.own == here) {
			return;
		}
		bool owned = false, first = false;
		if (!sharesTile(b.guid, here, owned, first) || (!owned && !first)) {
			return;
		}
		m.asideMs = now + 600;
		const Pt to = o.own.set() ? o.own : o.at.set() && o.at.z == here.z ? o.at : here;
		const Region in = where(here).region;
		Pt best;
		int32_t bestD = 0;
		for (const Pt r : bb::RING) {
			const Pt p { here.x + r.x, here.y + r.y, here.z };
			const auto tile = g_game().map.getTile(toPos(p));
			if (!freeGround(p) || where(p).region != in || scriptedItemOn(p) || (tile->getCreatures() && !tile->getCreatures()->empty())) {
				continue;
			}
			// straight steps look and cost less than diagonal ones
			const int32_t d = 4 * bb::dist(p, to) + (r.x != 0 && r.y != 0 ? 1 : 0);
			if (!best.set() || d < bestD) {
				best = p;
				bestD = d;
			}
		}
		if (best.set()) {
			m.goal = {};
			player->startAutoWalk({ getDirectionTo(toPos(here), toPos(best), false) }, false);
		}
	}

	/** Inside: the raid owns the tick. */
	static void inside(BotEngine &e, BotState &b, const std::shared_ptr<Player> &player, RaidMember &m, int64_t now) {
		s_evFastTickUntil[b.guid] = now + 3000;
		if (b.state != BotAIState::IDLE) {
			b.state = BotAIState::IDLE;
		}
		b.dwellUntil = 0;
		b.attackerId = 0;
		b.nextRerollTime = now + 30'000;
		if (b.hasWalkTarget || !b.pendingNavDest.empty()) {
			dropWalk(e, b);
		}
		if (!m.ready) {
			prepare(e, b, player, m);
		}
		const Pt here = toPt(b.currentPos);
		if (where(here).region == Region::OUTSIDE) {
			release(e, b.guid, s_run->raid.phase >= Phase::HOME ? "home" : "left_early");
			return;
		}
		const auto it = s_run->raid.orders.find(b.guid);
		if (it == s_run->raid.orders.end()) {
			return;
		}
		const bb::Order o = it->second;
		if (here != m.stillAt) {
			m.stillAt = here;
			m.stillSince = now;
		}
		bool wants = false;
		m.rush = o.rush;
		if (o.go == Go::GONE) { // it lives here
			release(e, b.guid, "home");
			return;
		}
		switch (o.go) {
			case Go::GONE:
			case Go::HOLD:
				if (m.goal.set()) {
					stopWalk(player);
					m.goal = {};
				}
				break;
			case Go::WALK:
				wants = o.at.z == here.z && bb::dist(here, o.at) > o.slack;
				walk(e, b, player, m, o.at, o.slack, now);
				break;
			case Go::THROUGH:
				wants = o.at.z == here.z;
				if (o.at.z == here.z && bb::dist(here, o.at) <= 1) {
					stepOn(e, b, player, m, o.at, now);
				} else {
					walk(e, b, player, m, o.at, 1, now);
				}
				break;
			case Go::USE:
				if (o.at.z == here.z && bb::dist(here, o.at) <= 1) {
					useThere(b, player, m, o.at, now);
				} else {
					walk(e, b, player, m, o.at, 1, now);
				}
				break;
		}
		// A bot that wants to go somewhere and does not get there in a minute is taken home. Not in a boss fight: somebody may just stand on its place.
		const Phase ph = s_run->raid.phase;
		if (!wants || ph == Phase::TRIGGER || ph == Phase::SETUP || ph == Phase::FIGHT) {
			m.stillSince = now;
		} else if (now - m.stillSince > STUCK_MS) {
			s_run->stuck++;
			botlog::warn("[RAID] stuck: bot='{}' guid={} role={} at=({},{},{}) wants=({},{},{}) why={} phase={} pathFails={}", b.name, b.guid, bb::roleName(m.role), here.x, here.y, here.z, o.at.x, o.at.y, o.at.z, o.goWhy, bb::phaseName(ph), m.pathFails);
			release(e, b.guid, "stuck");
			return;
		}
		if (player->getHealth() <= 0) {
			return;
		}
		stepAside(b, player, m, o, now);
		openBodies(e, b, player, m, now);
		aid(e, b, player, m, o, now);
		hit(e, b, player, m, o, now);
		if (s_w.trace == b.guid) {
			botlog::info("[RAID] trace '{}' {} at=({},{},{}) hp={} go={}:{} at=({},{},{})/{} aid={}:{} hit={}:{} foe={}", b.name, bb::phaseName(ph), here.x, here.y, here.z,
				player->getHealth() * 100 / std::max<int64_t>(1, player->getMaxHealth()), static_cast<int>(o.go), o.goWhy, o.at.x, o.at.y, o.at.z, o.slack, static_cast<int>(o.aid), o.aidWhy, static_cast<int>(o.hit), o.hitWhy, o.foe);
		}
		std::string line = fmt::format("RAID: {} {} - {}{}{}", s_run->raid.enc().name, bb::phaseName(ph), o.goWhy, o.aid != Aid::NONE ? fmt::format(", {}", o.aidWhy) : "", o.hit != Hit::NONE ? fmt::format(", hits ({})", o.hitWhy) : "");
		if (line != m.told && now - m.toldMs > 2000) {
			m.told = line;
			m.toldMs = now;
			e.castLog(b, line);
		}
	}

	// ---- leaving ------------------------------------------------------------------------------
	/**
	 * The one way out of the raid. `home`: it left through the pad of its city. Still in there (stuck, end, stop): the engine's
	 * hidden rescue home. Still on the way: it just stays where it is. After a death the ordinary respawn does the rest.
	 */
	static void release(BotEngine &e, uint32_t guid, const char* reason) {
		if (!s_run) {
			return;
		}
		const auto it = s_run->members.find(guid);
		if (it == s_run->members.end()) {
			return;
		}
		const RaidMember m = it->second;
		s_run->members.erase(it);
		s_run->crowd.forget(guid);
		s_run->left[reason]++;
		s_evFastTickUntil.erase(guid);
		s_noSplash.erase(guid);
		if (!s_gangByGuid.count(guid)) {
			s_gangNoAoe.erase(guid);
		}
		auto* b = botOf(e, guid);
		if (!b) {
			return;
		}
		const std::string_view why(reason);
		const bool dead = why == "death";
		const bool in = inThere(toPt(b->currentPos));
		const auto player = b->hibernated ? nullptr : b->getPlayer();
		if (player) {
			stopHit(*b, player);
			player->setChaseMode(true);
			for (const uint16_t id : { PIECE, SPLINTER }) {
				if (const int32_t n = s_run->plan->deep ? carried(player, id) : 0; n > 0) {
					player->removeItemOfType(id, static_cast<uint32_t>(n), -1, true);
				}
			}
			if (!dead) {
				stopWalk(player);
			}
		}
		const int64_t now = OTSYS_TIME();
		b->state = BotAIState::IDLE;
		b->dwellUntil = 0;
		dropWalk(e, *b);
		if (!dead) {
			if (in) {
				sendHome(e, *b);
			}
			e.syncTownIdToPos(*b);
			b->nextRerollTime = now + uniform_random(3000, 10000);
			// Through the pad of the city it came through; from there an ordinary journey to its own town.
			if (why == "home" && m.homeTown != 0 && m.homeTown != b->townId) {
				e.startTravel(*b, m.homeTown);
			}
		}
		botlog::debug("[RAID] leaves ({}): bot='{}' guid={} role={} at=({},{},{}) town={} home={} state={} left={}", reason, b->name, guid, bb::roleName(m.role), b->currentPos.x, b->currentPos.y, b->currentPos.z, b->townId, m.homeTown, botStateName(b->state), s_run->members.size());
	}
	static void sendHome(BotEngine &e, BotState &b) {
		if (b.hibernated || !b.getPlayer()) {
			const auto town = g_game().map.towns.getTown(b.townId > 0 ? b.townId : 8);
			if (town) {
				b.currentPos = b.lastPos = town->getTemplePosition();
			}
			return;
		}
		e.teleportToTemple(b, true);
	}
	/** Nobody belongs in there without a raid: after a restart in the middle of one, after a stop, after the end. */
	static int32_t sweep(BotEngine &e, const char* why) {
		int32_t n = 0;
		for (auto &b : e.bots_) {
			if (b.resident || member(b.guid) || b.currentPos.x == 0 || !inThere(toPt(b.currentPos))) {
				continue;
			}
			if (b.deathPauseUntil > 0) {
				continue;
			}
			const Position was = b.currentPos;
			sendHome(e, b);
			b.state = BotAIState::IDLE;
			b.dwellUntil = 0;
			++n;
			s_w.swept++;
			botlog::info("[RAID] sweep ({}): bot='{}' guid={} stood at ({},{},{}) without a raid -> ({},{},{})", why, b.name, b.guid, was.x, was.y, was.z, b.currentPos.x, b.currentPos.y, b.currentPos.z);
		}
		return n;
	}

	/** How the group looks right now, for the journal. */
	static void notice(const bb::Snap &s) {
		auto &run = *s_run;
		if (run.raid.phase < Phase::MARCH || run.raid.phase > Phase::FIGHT) {
			return;
		}
		RaidRun::Looks n;
		std::map<std::pair<int32_t, int32_t>, std::pair<int32_t, int32_t>> on; // tile -> members, of them standing
		const auto* tk = s.find(run.raid.tank);
		const bool foes = std::any_of(s.foes.begin(), s.foes.end(), [&](const bb::Foe &f) { return f.seen && tk && bb::dist(f.at, tk->at) <= 6; });
		n.steps = 1;
		for (const auto &m : s.members) {
			const Region r = where(m.at).region;
			if (r != Region::FIELD && r != Region::ROOM) {
				continue;
			}
			const auto it = run.members.find(m.id);
			auto &t = on[{ m.at.x, m.at.y }];
			t.first++;
			t.second += it != run.members.end() && OTSYS_TIME() - it->second.stillSince >= 700 && it->second.stillAt == m.at ? 1 : 0;
			n.members++;
			n.close += tk && tk->at.z == m.at.z && bb::dist(tk->at, m.at) <= 7 ? 1 : 0;
			if (foes && run.raid.phase == Phase::MARCH) {
				const auto o = run.raid.orders.find(m.id);
				n.fightMembers++;
				n.hitting += o != run.raid.orders.end() && o->second.hit != Hit::NONE ? 1 : 0;
			}
		}
		for (const auto &[at, t] : on) {
			n.shared += t.first - 1;
			n.stacked += std::max(0, t.second - 1);
		}
		for (auto* x : { &run.looks, &run.looks30 }) {
			x->steps += n.steps;
			x->members += n.members;
			x->stacked += n.stacked;
			x->shared += n.shared;
			x->close += n.close;
			x->fightMembers += n.fightMembers;
			x->hitting += n.hitting;
		}
	}
	/** The busiest tenth of a second against the average: 38 bots striking as one would be 20 times the average. */
	static std::string rhythm() {
		int32_t most = 0;
		for (const auto &[at, n] : s_run->strikeSlots) {
			most = std::max(most, n);
		}
		return fmt::format("strikes={} mostIn100ms={} usedTenths={}", s_run->strikes, most, s_run->strikeSlots.size());
	}
	static std::string looks(const RaidRun::Looks &x) {
		const double st = static_cast<double>(std::max<int64_t>(1, x.steps));
		return fmt::format("stacked={:.1f} shared={:.1f} near={}% hitting={}%", static_cast<double>(x.stacked) / st, static_cast<double>(x.shared) / st, x.close * 100 / std::max<int64_t>(1, x.members), x.hitting * 100 / std::max<int64_t>(1, x.fightMembers));
	}

	// ---- the eyes -----------------------------------------------------------------------------
	static bb::Snap look(BotEngine &e, int64_t now) {
		bb::Snap s;
		s.now = now;
		auto &run = *s_run;
		std::vector<uint32_t> gone;
		for (auto &[guid, m] : run.members) {
			auto* b = botOf(e, guid);
			if (!b || !b->active) {
				gone.push_back(guid);
				continue;
			}
			if (m.stage != Stage::INSIDE) {
				s.travelling++;
				continue;
			}
			const auto p = b->hibernated ? nullptr : b->getPlayer();
			if (!p || p->isRemoved() || p->getHealth() <= 0) {
				continue;
			}
			bb::Member x;
			x.id = guid;
			x.role = m.role;
			x.level = static_cast<int32_t>(p->getLevel());
			x.at = toPt(p->getPosition());
			x.hpPct = static_cast<int32_t>(p->getHealth() * 100 / std::max<int64_t>(1, p->getMaxHealth()));
			x.mpPct = p->getMaxMana() > 0 ? static_cast<int32_t>(static_cast<int64_t>(p->getMana()) * 100 / p->getMaxMana()) : 100;
			x.homePad = m.gate->homePad;
			if (run.plan->deep) {
				lookDeep(run, m, p, x);
			}
			if (bb::isKnight(m.role)) {
				x.tauntReady = spellReady(p, "exeta res");
			}
			if (m.role == bb::Role::HEALER) {
				x.massReady = spellReady(p, "exura gran mas res");
			}
			if (run.raid.phase == Phase::HOME && !run.plan->deep) {
				for (uint32_t i = 0; i < 3; ++i) {
					if (m.chestTries[i] < 3 && p->getStorageValue(ST_WZ_REWARD + i) == 1) {
						x.chests |= static_cast<uint8_t>(1u << i);
					}
				}
			}
			s.members.push_back(x);
		}
		for (const uint32_t g : gone) {
			release(e, g, "logged_out");
		}
		const auto &enc = run.raid.enc();
		const bool out = run.raid.phase >= Phase::ENTER && run.raid.phase <= Phase::BACK;
		if (out) {
			std::unordered_set<uint32_t> had;
			std::vector<Pt> from;
			for (const auto &x : s.members) {
				const Region r = where(x.at).region;
				if ((r != Region::FIELD && r != Region::ROOM) || std::any_of(from.begin(), from.end(), [&](Pt p) { return bb::dist(p, x.at) <= 3; })) {
					continue;
				}
				from.push_back(x.at);
				for (const auto &c : Spectators().find<Monster>(toPos(x.at), false, 10, 10, 10, 10)) {
					const auto mon = c ? c->getMonster() : nullptr;
					if (!mon || mon->isRemoved() || mon->getHealth() <= 0 || !had.insert(mon->getID()).second) {
						continue;
					}
					if (const auto master = mon->getMaster(); master && master->getPlayer()) {
						continue;
					}
					bb::Foe f;
					f.id = mon->getID();
					const std::string name = asLowerCaseString(mon->getName());
					f.kind = kindOf(name);
					f.immune = isImmuneNow(name);
					f.at = toPt(mon->getPosition());
					f.hpPct = static_cast<int32_t>(mon->getHealth() * 100 / std::max<int64_t>(1, mon->getMaxHealth()));
					f.seen = !mon->isInvisible();
					if (const auto a = mon->getAttackedCreature(); a && a->getPlayer() && run.members.contains(a->getPlayer()->getGUID())) {
						f.aims = a->getPlayer()->getGUID();
					}
					// The Baron and the Duke change their name in the fight.
					if (f.kind == bb::FoeKind::BOSS && (run.plan->deep ? enc.room.has(f.at) : asLowerCaseString(enc.boss) == name)) {
						if (run.bossId == 0 || (run.plan->deep && run.bossId != f.id)) {
							run.bossId = f.id;
							botlog::info("[RAID] {} is here: hp={} at=({},{},{})", mon->getName(), mon->getHealth(), f.at.x, f.at.y, f.at.z);
						}
						const auto dmg = mon->getDamageMap();
						for (auto &x2 : s.members) {
							if (const auto* b = botOf(e, x2.id); b && b->getPlayer()) {
								x2.tagged = dmg.contains(b->getPlayer()->getID());
							}
						}
					}
					s.foes.push_back(f);
				}
			}
		}
		if (run.bossWz != run.raid.wz) {
			run.bossWz = run.raid.wz;
			run.bossId = 0;
			run.bossDead = false;
		}
		if (run.bossId != 0 && !run.bossDead) {
			const auto boss = g_game().getCreatureByID(run.bossId);
			// Of the deep ones only what is certain counts: they are changed into others, and the exit of the room changes with their death.
			run.bossDead = run.plan->deep ? (boss && boss->getHealth() <= 0) || itemOn(enc.roomExit, EXIT_OPEN, EXIT_OPEN) != nullptr : !boss || boss->isRemoved() || boss->getHealth() <= 0;
		}
		s.bossKilled = run.bossDead;
		s.locked = !run.plan->deep && roomLocked(enc.boss);
		switch (enc.mech) {
			case bb::Mech::CRYSTAL:
				s.triggered = luaGlobal(GS_CRYSTAL) >= 1;
				s.triggerReady = !s.triggered;
				s.portalOpen = itemOn(enc.portal, PORTAL_ITEM, PORTAL_ITEM) != nullptr;
				break;
			case bb::Mech::VERSPEROTH:
				s.triggered = luaGlobal(GS_VERSPEROTH) >= 1;
				s.triggerReady = !s.triggered;
				s.portalOpen = itemOn(enc.portal, PORTAL_ITEM, PORTAL_ITEM) != nullptr;
				break;
			case bb::Mech::WALL: {
				const auto brick = itemOn({ bb::wall::X, 31977, bb::wall::Z }, WALL_FIRST, WALL_LAST);
				s.wall = brick ? brick->getID() - WALL_FIRST : 3;
				s.portalOpen = !brick;
				break;
			}
			case bb::Mech::GEODE: {
				s.given = std::max(0, luaGlobal(GS_GEODE[static_cast<size_t>(run.raid.wz) % std::size(GS_GEODE)]));
				s.triggered = s.given > 0;
				s.triggerReady = s.given < run.raid.t.pieces;
				s.portalOpen = itemOn(enc.portal, PORTAL_ITEM, PORTAL_ITEM) != nullptr;
				s.locked = !s.triggerReady && !s.portalOpen; // for half an hour after the last piece
				for (size_t i = 0; i < std::min(s.lying.size(), enc.feed.size()); ++i) {
					s.lying[i] = itemsOn(enc.feed[i], PIECE);
				}
				dangers(run, s);
				break;
			}
		}
		s.free = freeGround;
		return s;
	}

	/** What only the plan of the Dangerous Depths asks about a member. */
	static void lookDeep(const RaidRun &run, const RaidMember &m, const std::shared_ptr<Player> &p, bb::Member &x) {
		if (m.gate->townId == wz::ENTRANCES[0].townId) {
			x.homePad = {}; // Kazordoon: the way home ends there
		}
		x.pieces = carried(p, PIECE);
		const auto w = static_cast<size_t>(run.raid.wz);
		for (size_t i = 0; i < run.raid.enc().mines.size() && w < std::size(ST_CRYSTAL_UNTIL); ++i) {
			if (m.mineTries[(w * 2 + i) % m.mineTries.size()] < 3 && p->getStorageValue(ST_CRYSTAL_UNTIL[w][i]) <= realNow()) {
				x.canMine |= static_cast<uint8_t>(1u << i);
			}
		}
		if (m.role == bb::Role::MAGE || m.role == bb::Role::HEALER) {
			x.shield = static_cast<int32_t>(p->getManaShield());
			// As everywhere: not without mana to spare, and only when it is needed. Here one strike can take 1500.
			x.shieldReady = x.mpPct > 40 && (x.hpPct <= 50 || p->getHealth() < SHIELD_MIN_HP) && spellReady(p, "utamo vita");
		}
	}
	/** The holes of the Baron and the pipes of the Count show two or three seconds before where it will burn. */
	static void dangers(RaidRun &run, bb::Snap &s) {
		const bb::Boss k = run.raid.enc().bossKind;
		const bool holes = k == bb::Boss::BARON, pipes = k == bb::Boss::COUNT;
		if (run.raid.phase < Phase::PORTAL || run.raid.phase > Phase::LEAVE || (!holes && !pipes)) {
			run.signs.fill(0);
			return;
		}
		const std::span<const dp::Danger> list = holes ? std::span<const dp::Danger>(dp::HOLES) : std::span<const dp::Danger>(dp::PIPES);
		for (size_t i = 0; i < list.size(); ++i) {
			const auto &d = list[i];
			if (!itemOn(d.sign, static_cast<uint16_t>(d.item), static_cast<uint16_t>(d.item))) {
				run.signs[i] = 0;
				continue;
			}
			if (run.signs[i] == 0) {
				run.signs[i] = s.now;
			}
			if (s.now <= run.signs[i] + d.ms + STEP_MS) {
				s.hazards.push_back({ d.box, run.signs[i] + d.ms });
			}
		}
	}

	static std::string results() {
		std::string r;
		for (int32_t i = 0; i < 3; ++i) {
			const auto &x = s_run->raid.results[static_cast<size_t>(i)];
			if (((s_run->raid.todo >> i) & 1) != 0) {
				r += fmt::format("{}wz{}={} ({})", r.empty() ? "" : ", ", i + s_run->plan->first, x.killed ? "killed" : x.tried ? "failed"
				                                                                                             : "not tried",
					x.tried ? x.why : "-");
			}
		}
		return r;
	}
	static void finish(BotEngine &e, const char* why) {
		auto &run = *s_run;
		std::vector<uint32_t> rest;
		for (const auto &[g, m] : run.members) {
			rest.push_back(g);
		}
		for (const uint32_t g : rest) {
			release(e, g, "end");
		}
		std::string left;
		for (const auto &[k, n] : run.left) {
			left += fmt::format(" {}={}", k, n);
		}
		s_w.lastResult = fmt::format("{} {} after {} min: {}; {} called, {} arrived, {} deaths", run.plan->name, why, (OTSYS_TIME() - run.startMs) / 60000, results(), run.called, run.arrived, run.deaths);
		botlog::info("[RAID] end ({}): {}; died in its three warzones = {}/{}/{}; stuck={} padFails={} takenOutAtTheEnd={} rewards={} splinters={} fed={} bodies={}/{} efficiency={}% skipped={}; {}; {}; crowd steps={} squeezed={} plans={}; left:{}; director avg={}us max={}us, orders avg={}us per step", why, s_w.lastResult, run.diedIn[0],
			run.diedIn[1], run.diedIn[2], run.stuck, run.padFails, rest.size(), run.rewards, run.splinters, run.fed, run.bodiesOpened, run.bodiesSeen, run.efficiency, BotEngine::raidTurnsLost() - run.lostBefore, looks(run.looks), rhythm(), run.crowd.steps, run.crowd.squeezed, run.crowd.plans, left, run.steps ? run.stepUs / run.steps : 0, run.stepMaxUs, run.steps ? run.execUs / run.steps : 0);
		const bool counted = run.counted;
		auto &day = dayOf(*run.plan);
		s_run.reset();
		s_w.runs++;
		avoidPads(false);
		if (!counted) {
			day.retryAt = OTSYS_TIME() + RETRY_MS;
		}
		s_w.startAt = std::max(s_w.startAt, OTSYS_TIME() + REST_MS);
		s_w.nextSweepMs = OTSYS_TIME() + 5000;
	}

	static RaidWorld::Day &dayOf(const Plan &plan) {
		return s_w.days[static_cast<size_t>(&plan - PLANS.data())];
	}
	/** For the command: when it starts next. */
	static std::string daily(const Plan &plan) {
		const auto at = bb::ClockTime::parse(g_configManager().getString(plan.time));
		if (!at.set()) {
			return fmt::format("{} no daily start", plan.name);
		}
		const bool today = at.on(realNow()) > realNow();
		return fmt::format("{} daily at {:02}:{:02} ({})", plan.name, at.hour, at.minute, s_run && s_run->plan == &plan ? "running" : dayOf(plan).due ? "due now" : today ? "next: today" : "next: tomorrow");
	}
	static bool enabled() {
		return s_w.on && g_configManager().getBoolean(BOT_RAID_ENABLE);
	}
	/** Listens to the clock, also while a raid is running. */
	static void listen(int64_t now) {
		if (now < s_w.nextLookMs) {
			return;
		}
		s_w.nextLookMs = now + 10'000;
		for (const auto &plan : PLANS) {
			auto &day = dayOf(plan);
			const std::string &text = g_configManager().getString(plan.time);
			const auto at = bb::ClockTime::parse(text);
			if (day.told != text) {
				day.told = text;
				if (at.set() || text == "0" || text == "off") {
					botlog::info("[RAID] {}: {}", plan.name, at.set() ? "every day at " + text : "no daily start");
				} else {
					botlog::warn("[RAID] {}: '{}' in config.lua is no time like \"21:00\", so there is no daily start", plan.name, text);
				}
			}
			if (!at.set() || !enabled()) {
				day.due = false;
			}
			if (!day.bell.look(at, realNow()) || !enabled()) {
				continue;
			}
			if (s_run && s_run->plan == &plan) {
				botlog::info("[RAID] {}: it is {}, but this raid is already running", plan.name, text);
				continue;
			}
			day.due = true;
			day.retryAt = 0;
			day.attempts = 0;
			botlog::info("[RAID] {}: it is {}, {}", plan.name, text, s_run ? "it starts after the raid that is running" : "time to go");
		}
	}
	/** Starts what is due: one raid at a time, and again half an hour later if too few bots were free. */
	static void schedule(BotEngine &e, int64_t now) {
		if (!enabled() || now < s_w.bootMs + SETTLE_MS || now < s_w.startAt) {
			return;
		}
		for (const auto &plan : PLANS) {
			auto &day = dayOf(plan);
			if (!day.due || now < day.retryAt) {
				continue;
			}
			if (++day.attempts > MAX_ATTEMPTS) {
				botlog::info("[RAID] no {} today: {} attempts failed", plan.name, MAX_ATTEMPTS);
				day.due = false;
				continue;
			}
			day.retryAt = now + RETRY_MS;
			std::string err;
			if (start(e, plan, "daily", ~0u, 0, err)) {
				return;
			}
		}
	}

	static void tick(BotEngine &e, int64_t now) {
		if (s_w.bootMs == 0) {
			s_w.bootMs = now;
			s_w.nextSweepMs = now + 30'000;
		}
		listen(now);
		if (!s_run) {
			if (now >= s_w.nextSweepMs) {
				s_w.nextSweepMs = now + SWEEP_MS;
				sweep(e, s_w.runs == 0 ? "start" : "clean-up");
			}
			schedule(e, now);
			return;
		}
		auto &run = *s_run;
		run.paths = 0;
		if (now >= run.nextWakeMs) {
			for (auto &[guid, m] : run.members) {
				if (m.stage == Stage::ASLEEP && now >= m.arriveAt) {
					if (auto* b = botOf(e, guid)) {
						wake(e, *b, m, now); // may release: nothing of the map is touched after it
					}
					break;
				}
			}
		}
		if (now < run.nextStepMs) {
			return;
		}
		run.nextStepMs = now + STEP_MS;
		run.crowd.tidy(now);
		const uint64_t t0 = botMonoUs();
		const Phase was = run.raid.phase;
		const bb::Snap s = look(e, now);
		run.raid.step(s);
		notice(s);
		lookForBodies(e, now);
		for (const auto &line : run.raid.log) {
			botlog::info("[RAID] {}", names(e, line));
		}
		run.raid.log.clear();
		const uint64_t us = botMonoUs() - t0;
		run.steps++;
		run.stepUs += us;
		run.stepMaxUs = std::max(run.stepMaxUs, us);
		const Phase is = run.raid.phase;
		if (was == Phase::GATHER && is == Phase::ENTER) {
			run.counted = true;
			dayOf(*run.plan).due = false;
			// Whoever is still on the way when it starts stays outside.
			std::vector<uint32_t> late;
			for (const auto &[g, m] : run.members) {
				if (m.stage != Stage::INSIDE) {
					late.push_back(g);
				}
			}
			for (const uint32_t g : late) {
				release(e, g, "too_late");
			}
		}
		if (now >= run.nextLineMs) {
			run.nextLineMs = now + (run.raid.phase == Phase::TRIGGER && run.raid.enc().mech == bb::Mech::WALL ? 10'000 : 30'000);
			botlog::info("[RAID] {} {}", line(s), looks(run.looks30));
			run.looks30 = {};
		}
		if (is == Phase::DONE) {
			finish(e, "done");
		}
	}
	/** Numbers of members in a line of the core become names. */
	static std::string names(BotEngine &e, const std::string &line) {
		static const std::regex num("\\b[0-9]{4,}\\b");
		std::string out;
		auto pos = line.cbegin();
		for (std::sregex_iterator it(line.begin(), line.end(), num), end; it != end; ++it) {
			out.append(pos, line.cbegin() + it->position());
			const auto* b = botOf(e, static_cast<uint32_t>(std::strtoul(it->str().c_str(), nullptr, 10)));
			out += b ? "'" + b->name + "'" : it->str();
			pos = line.cbegin() + it->position() + it->length();
		}
		out.append(pos, line.cend());
		return out;
	}
	/** Where the weeper, its parasites and the wall team stand. */
	static std::string wallLine(const bb::Snap &s) {
		const auto &r = s_run->raid;
		std::string out = fmt::format(" wall={}", s.wall);
		if (r.phase != Phase::TRIGGER) {
			return out;
		}
		int32_t plugs = 0, closed = 0;
		for (const auto &m : s.members) {
			if (const auto it = r.mem.find(m.id); it != r.mem.end() && it->second.plug.set()) {
				plugs++;
				closed += m.at == it->second.plug ? 1 : 0;
			}
		}
		const auto* tk = s.find(r.tank);
		out += fmt::format(" plugged={} cull={} team={}/{} tank=({},{})", r.plugged ? 1 : 0, r.cull ? 1 : 0, closed, plugs, tk ? tk->at.x : 0, tk ? tk->at.y : 0);
		for (const auto &f : s.foes) {
			if (f.kind == bb::FoeKind::WEEPER && bb::dist(f.at, bb::wall::HOME) <= bb::wall::STRAY) {
				out += fmt::format(" weeper=({},{}){}", f.at.x, f.at.y, f.aims == r.tank ? "" : "*"); // * = it is after somebody else
			} else if (f.kind == bb::FoeKind::PARASITE) {
				out += fmt::format(" parasite=({},{}){}%", f.at.x, f.at.y, f.hpPct);
			}
		}
		return out;
	}
	static std::string line(const bb::Snap &s) {
		const auto &r = s_run->raid;
		std::array<int32_t, 6> at {};
		int32_t hp = 0, low = 0, pieces = 0;
		for (const auto &m : s.members) {
			at[static_cast<size_t>(where(m.at).region)]++;
			hp += m.hpPct;
			low += m.hpPct < 40 ? 1 : 0;
			pieces += m.pieces;
		}
		const auto* tk = s.find(r.tank);
		const auto* b = r.phase == Phase::FIGHT ? s.foe(s_run->bossId) : nullptr;
		return fmt::format("{} {} {}s: inside={} (base={} alpha={} ante={} field={} room={}) travelling={} hpAvg={} low={} tank={}% front={} foes={}{}{} deaths={}", r.enc().name, bb::phaseName(r.phase),
			(s.now - r.since) / 1000, s.members.size(), at[1], at[2], at[3], at[4], at[5], s.travelling, s.members.empty() ? 0 : hp / static_cast<int32_t>(s.members.size()), low, tk ? tk->hpPct : 0,
			r.front, s.foes.size(), r.enc().mech == bb::Mech::WALL ? wallLine(s) : r.enc().mech == bb::Mech::GEODE ? fmt::format(" geode={} pieces={}", s.given, pieces) : "", b ? fmt::format(" boss={}%", b->hpPct) : "", s_run->deaths);
	}
};

// ---- what the engine calls --------------------------------------------------------------------
bool BotEngine::isRaidMember(uint32_t guid) const {
	return RaidOps::member(guid) != nullptr;
}
bool BotEngine::areBossRaidMates(uint32_t guidA, uint32_t guidB) const {
	return isRaidInside(guidA) && isRaidInside(guidB);
}
bool BotEngine::isRaidInside(uint32_t guid) const {
	const auto* m = RaidOps::member(guid);
	return m && m->stage == Stage::INSIDE;
}
bool BotEngine::raidLootClaimed(uint32_t guid, const std::shared_ptr<Container>& corpse) const {
	return s_run && isRaidInside(guid) && RaidOps::bodyKnown(corpse);
}
void BotEngine::raidTick(int64_t nowMs) {
	RaidOps::tick(*this, nowMs);
}

bool BotEngine::tickRaid(BotState &bot, const std::shared_ptr<Player> &player) {
	auto* m = RaidOps::member(bot.guid);
	if (!m) {
		return false;
	}
	const int64_t now = OTSYS_TIME();
	const uint64_t t0 = botMonoUs();
	if (m->stage != Stage::INSIDE && RaidOps::where(toPt(bot.currentPos)).region != Region::OUTSIDE) {
		m->stage = Stage::INSIDE;
		m->pathFails = 0;
		m->goal = {};
		s_run->arrived++;
		if (bot.hasWalkTarget) {
			RaidOps::dropWalk(*this, bot);
		}
	}
	bool owned = true;
	if (m->stage != Stage::INSIDE) {
		m->stage = Stage::JOURNEY; // somebody woke it on the way
		owned = RaidOps::journey(*this, bot, player, *m, now);
	} else {
		RaidOps::inside(*this, bot, player, *m, now);
	}
	if (s_run) {
		s_run->execUs += botMonoUs() - t0;
	}
	return owned;
}

/** Asleep on the way: the timer of raidTick runs, nothing else. */
bool BotEngine::virtualTickRaid(BotState &bot) {
	return RaidOps::member(bot.guid) != nullptr;
}

/** A member near its pad or inside stays awake; one that is still on a long way may go to sleep (raidOnHibernate). */
bool BotEngine::raidRefusesHibernate(const BotState &bot, std::string_view path) const {
	const auto* m = RaidOps::member(bot.guid);
	if (!m || path == "admin") {
		return false;
	}
	return m->stage == Stage::INSIDE || bb::dist(toPt(bot.currentPos), m->gate->pad) <= 40;
}
void BotEngine::raidOnHibernate(BotState &bot) {
	auto* m = RaidOps::member(bot.guid);
	if (!m) {
		return;
	}
	if (m->stage == Stage::INSIDE) {
		RaidOps::release(*this, bot.guid, "put_to_sleep"); // an operator's hibernate
		return;
	}
	m->stage = Stage::ASLEEP;
	m->arriveAt = OTSYS_TIME() + RaidOps::etaMs(bot, *m->gate);
	bot.state = BotAIState::DWELLING;
	bot.dwellUntil = OTSYS_TIME() + 2 * 3600 * 1000LL;
	RaidOps::dropWalk(*this, bot);
}
/** From pauseBotForDeath, before it notes the state to go on with. */
void BotEngine::raidNoteDeath(BotState &bot) {
	const auto* m = RaidOps::member(bot.guid);
	if (!m) {
		return;
	}
	const auto w = RaidOps::where(toPt(bot.currentPos));
	s_run->deaths++;
	if (w.wz >= 0 && w.wz < 3) {
		s_run->diedIn[static_cast<size_t>(w.wz)]++;
	}
	std::string by = "?";
	if (const auto p = bot.getPlayer()) {
		if (const auto k = g_game().getCreatureByID(p->lastHitCreatureId)) {
			by = k->getName();
		}
	}
	botlog::info("[RAID] death {}: bot='{}' level={} role={} in {} {} phase={} at=({},{},{}) by '{}'", s_run->deaths, bot.name, bot.cachedLevel, bb::roleName(m->role), s_run->raid.enc().name, bb::regionName(w.region),
		bb::phaseName(s_run->raid.phase), bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, by);
	RaidOps::release(*this, bot.guid, "death");
}

int32_t BotEngine::raidEfficiencyOf(uint32_t guid) const {
	return RaidOps::member(guid) ? s_run->efficiency : 0;
}

/** For the cast: what this bot is doing. Empty = not in a raid. */
std::string BotEngine::raidStatusText(uint32_t guid) const {
	const auto* m = RaidOps::member(guid);
	if (!m) {
		return "";
	}
	if (m->stage != Stage::INSIDE) {
		return fmt::format("BOSS RAID ({}) as {} -- on the way to the gnome entrance of {}", s_run->plan->name, bb::roleName(m->role), m->gate->city);
	}
	const auto &r = s_run->raid;
	return fmt::format("BOSS RAID {} ({}) as {} -- {} for {}s", r.enc().name, r.enc().boss, r.tank == guid ? "main tank" : bb::roleName(m->role), bb::phaseName(r.phase), (OTSYS_TIME() - r.since) / 1000);
}

/** /cavebot raid [status | start [1,2,3 | 4,5,6 | deep] [weakest] [again] | hold <minutes> [deep] | home | stop | on | off | members | trace <bot>|off] */
std::string BotEngine::raidCommand(const std::string &arg) {
	const auto planIn = [](const std::string &text) -> const Plan & {
		return text.find("deep") != std::string::npos || text.find_first_of("456") != std::string::npos ? PLANS[1] : PLANS[0];
	};
	std::istringstream in(arg);
	std::string cmd, rest;
	in >> cmd;
	std::getline(in, rest);
	while (!rest.empty() && rest.front() == ' ') {
		rest.erase(0, 1);
	}
	if (cmd == "on" || cmd == "off") {
		s_w.on = cmd == "on";
		return fmt::format("Boss raids are {}{}.", s_w.on ? "on" : "off", s_w.on && !g_configManager().getBoolean(BOT_RAID_ENABLE) ? ", but botRaidEnable is false in config.lua" : "");
	}
	if (cmd == "start") {
		uint32_t which = 0;
		const Plan &plan = planIn(rest);
		for (const char c : rest) {
			which |= c >= '0' + plan.first && c <= '2' + plan.first ? 1u << (c - '0' - plan.first) : 0u;
		}
		const auto has = [&](const char* word) { return rest.find(word) != std::string::npos; };
		std::string err;
		return RaidOps::start(*this, plan, "command", which == 0 ? ~0u : which, 0, err, has("weakest"), has("again")) ? fmt::format("The raid is called ({}): {} bots are on their way.", plan.name, s_run->called) : "No raid: " + err + ".";
	}
	if (cmd == "hold") {
		std::string err;
		const int64_t min = std::clamp<int64_t>(std::strtoll(rest.c_str(), nullptr, 10), 1, 60);
		return RaidOps::start(*this, planIn(rest), "hold test", ~0u, min * 60'000, err) ? fmt::format("{} bots come to the meeting place of {}, wait until {} min are over and go home.", s_run->called, s_run->plan->name, min) : "No raid: " + err + ".";
	}
	if (cmd == "trace") {
		s_w.trace = 0;
		for (const auto &b : bots_) {
			if (b.name == rest) {
				s_w.trace = b.guid;
			}
		}
		return s_w.trace ? "Tracing " + rest + "." : "Trace off.";
	}
	if (cmd == "sweep") {
		return s_run ? "A raid is running." : fmt::format("{} bots sent home.", RaidOps::sweep(*this, "command"));
	}
	if (cmd == "home" || cmd == "stop") {
		if (!s_run) {
			return "No raid is running.";
		}
		if (cmd == "stop") {
			RaidOps::finish(*this, "stopped");
			return "The raid is over, everybody was taken home.";
		}
		s_run->raid.go(Phase::HOME, OTSYS_TIME(), "command");
		return "The raid goes home through the pads.";
	}
	std::string out = fmt::format("Boss raids: {}, {}, {}. Last result: {}.", RaidOps::enabled() ? "on" : "off", RaidOps::daily(PLANS[0]), RaidOps::daily(PLANS[1]), s_w.lastResult);
	if (!s_run) {
		return out;
	}
	const auto &r = s_run->raid;
	out += fmt::format("\nRunning ({}): {} {} for {}s, {} members ({} called, {} arrived, {} deaths). {}", s_run->why, r.enc().name, bb::phaseName(r.phase), (OTSYS_TIME() - r.since) / 1000, s_run->members.size(), s_run->called,
		s_run->arrived, s_run->deaths, RaidOps::results());
	if (cmd == "members") {
		for (const auto &[g, m] : s_run->members) {
			const auto* b = RaidOps::botOf(*this, g);
			if (!b) {
				continue;
			}
			const auto o = r.orders.find(g);
			out += fmt::format("\n{} (level {}) {} from {} at ({},{},{}) {}", b->name, b->cachedLevel, r.tank == g ? "main tank" : bb::roleName(m.role), m.gate->city, b->currentPos.x, b->currentPos.y, b->currentPos.z,
				m.stage == Stage::INSIDE ? (o != r.orders.end() ? o->second.goWhy : "-") : m.stage == Stage::ASLEEP ? "travels asleep"
				                                                                                                     : "walks to the pad");
		}
	}
	return out;
}
