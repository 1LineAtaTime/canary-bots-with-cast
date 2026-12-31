/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_resident.cpp -- The residents of the starter islands (Rookgaard, Dawnport, Newhaven).
//
// A few low-level bots per island that stand and walk around the NPCs there and do nothing else: they do not hunt,
// trade, chat, join parties or guilds, and never leave their island. Their rows are on an account of their own
// (data/scripts/lib/bot_residents.lua creates them), `BotState::resident` marks them, and the engine drives them
// here instead of in the normal state machine.
//
//   where    data/bot/authored/resident_spots.csv, checked against the live map at start (bot_residentcore.hpp). The
//            result is a set of tiles split into areas; a resident only ever stands and walks on them.
//   awake    walks from spot to spot of its area, stays there for a while, greets the NPC of the spot.
//   asleep   changes its spot now and then, anywhere on the island. Nothing else is simulated.
//   gear     data/bot/authored/resident_equipment.csv.
//
// `/cavebot resident status|list|check`, and `[RESIDENT] 60s` in the log.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

#include "game/scheduling/save_manager.hpp"

#include <charconv>
#include <functional>
#include <sstream>

using botresident::Cell;
using botresident::Island;

namespace {
	constexpr int32_t STAY_MIN_MS = 30000;
	constexpr int32_t STAY_MAX_MS = 8 * 60000;
	constexpr int32_t STROLL_MIN_MS = 3000; // a short stop on a stroll
	constexpr int32_t STROLL_MAX_MS = 15000;
	constexpr int32_t TURN_MIN_MS = 15000;
	constexpr int32_t TURN_MAX_MS = 60000;
	constexpr int64_t OFFER_EVERY_MS = 5000; // a refused wake is not looked at again before
	constexpr int64_t LOOK_EVERY_MS = 500;
	constexpr int64_t BLOCKED_MS = 3000; // waits this long for somebody in the way
	constexpr int64_t CLOSED_MS = 10 * 60000; // walks around a thing on the way this long
	constexpr int64_t HEAL_AFTER_MS = 10000;
	constexpr int64_t FOE_LOOK_MS = 1000; // like an idle bot
	constexpr int64_t FOE_GONE_MS = 5000;
	constexpr int64_t POPULATION_EVERY_MS = 5000; // once everybody who should be is online
	constexpr int32_t LOGINS_PER_PASS = 4; // and island
	const Position STAGING { 31970, 32283, 7 }; // where bots without a place are kept (bot_manager.lua)

	Cell cellOf(const Position& p) {
		return { p.x, p.y, p.z };
	}
	Position positionOf(const Cell& c) {
		return { static_cast<uint16_t>(c.x), static_cast<uint16_t>(c.y), static_cast<uint8_t>(c.z) };
	}

	// 30 s to 8 min, short stays more often than long ones (3 min on average).
	int32_t stayFor() {
		const double part = uniform_random(0, 1000) / 1000.0;
		return STAY_MIN_MS + static_cast<int32_t>((STAY_MAX_MS - STAY_MIN_MS) * part * part);
	}

	// Nobody and nothing on it right now.
	bool isOpen(const Cell& c) {
		const auto& tile = g_game().map.getTile(positionOf(c));
		return tile && tile->getCreatureCount() == 0 && !tile->getFieldItem();
	}

	std::shared_ptr<Npc> npcAt(const Position& from, const Cell& home) {
		std::shared_ptr<Npc> best;
		int32_t bestDistance = 99;
		for (const auto& creature : Spectators().find<Npc>(from, false, 7, 7, 7, 7)) {
			const auto& npc = creature->getNpc();
			if (npc && cellOf(npc->getMasterPos()) == home) {
				const int32_t d = botresident::distance(cellOf(npc->getPosition()), cellOf(from));
				if (d < bestDistance) {
					best = npc;
					bestDistance = d;
				}
			}
		}
		return best;
	}
}

// ---- Who -----------------------------------------------------------------------------------------------------------

void BotEngine::rememberResident(BotState& bot, const std::shared_ptr<Player>& player) {
	Resident& r = residents_[bot.guid];
	r = {};
	// The rank says who goes online first; bot_residents.lua keeps it in a storage of the character.
	constexpr uint32_t STORAGE_RANK = 22300001;
	const auto& town = player->getTown();
	const int32_t rank = player->getStorageValue(STORAGE_RANK);
	if (!town || !botresident::islandOfTown(town->getID(), r.island) || rank < 1 || rank > botresident::RANKS) {
		botlog::warn("[RESIDENT] '{}' has no island or no rank (town {}, rank {}): it stays offline", bot.name, town ? town->getID() : 0, rank);
		return;
	}
	r.rank = rank;
	bot.townId = town->getID();
	bot.townName = std::string(botresident::islandName(r.island));
}

void BotEngine::forgetResident(uint32_t guid) {
	if (residents_.erase(guid) > 0) {
		residentSpots_.release(guid);
	}
}

// ---- Where ---------------------------------------------------------------------------------------------------------

std::string BotEngine::loadResidentData() {
	residentPlacesReady_ = false;
	residentKits_.clear();
	const uint64_t t0 = botMonoUs();
	std::vector<botresident::Spot> wanted;
	try {
		const auto t = BotCsvTable::load(std::string(BOT_AUTHORED_DIR) + "/resident_spots.csv",
			{ "island", "area", "x", "y", "z", "kind", "radius", "facing", "npc", "talk" }, {});
		for (size_t row = 0; row < t.rowCount(); ++row) {
			botresident::Spot s;
			if (!botresident::parseIsland(t.raw(row, "island"), s.island)) {
				t.fail(row, "island", "unknown island");
			}
			if (!botresident::parseKind(t.raw(row, "kind"), s.kind)) {
				t.fail(row, "kind", "npc, temple or street");
			}
			s.area = t.raw(row, "area");
			s.pos = { static_cast<int32_t>(t.getInt(row, "x", 1, 65535)), static_cast<int32_t>(t.getInt(row, "y", 1, 65535)), static_cast<int32_t>(t.getInt(row, "z", 0, 15)) };
			s.radius = static_cast<int32_t>(t.getInt(row, "radius", 0, 2));
			s.facing = botresident::parseFacing(t.raw(row, "facing"));
			s.npc = botCsvLower(t.raw(row, "npc"));
			s.talk = t.raw(row, "talk") == "hi" ? botresident::Talk::Hi : botresident::Talk::None;
			wanted.push_back(std::move(s));
		}

		const auto k = BotCsvTable::load(std::string(BOT_AUTHORED_DIR) + "/resident_equipment.csv",
			{ "island", "vocation", "level_min", "level_max", "head", "armor", "legs", "feet", "weapon", "offhand", "ammo", "quiver", "backpack", "bag" }, { "note" });
		const auto itemId = [&](size_t row, const std::string& column, const std::string& text) -> uint16_t {
			uint32_t id = 0;
			const auto result = std::from_chars(text.data(), text.data() + text.size(), id);
			if (result.ec != std::errc {} || result.ptr != text.data() + text.size() || id == 0 || id >= Item::items.size() || Item::items[id].id == 0) {
				k.fail(row, column, "no such item: " + text);
			}
			return static_cast<uint16_t>(id);
		};
		for (size_t row = 0; row < k.rowCount(); ++row) {
			ResidentKit kit;
			if (!botresident::parseIsland(k.raw(row, "island"), kit.island)) {
				k.fail(row, "island", "unknown island");
			}
			kit.vocation = static_cast<int32_t>(k.getInt(row, "vocation", 0, 9));
			kit.levelMin = static_cast<int32_t>(k.getInt(row, "level_min", 1, 20));
			kit.levelMax = static_cast<int32_t>(k.getInt(row, "level_max", kit.levelMin, 20));
			static const std::array<std::pair<const char*, Slots_t>, 8> s_slots { { { "head", CONST_SLOT_HEAD }, { "armor", CONST_SLOT_ARMOR }, { "legs", CONST_SLOT_LEGS },
				{ "feet", CONST_SLOT_FEET }, { "weapon", CONST_SLOT_LEFT }, { "offhand", CONST_SLOT_RIGHT }, { "ammo", CONST_SLOT_AMMO }, { "backpack", CONST_SLOT_BACKPACK } } };
			for (const auto& [column, slot] : s_slots) {
				if (const std::string& text = k.raw(row, column); !text.empty()) {
					kit.worn.emplace_back(slot, itemId(row, column, text));
				}
			}
			if (const std::string& text = k.raw(row, "quiver"); !text.empty()) {
				kit.ammo = itemId(row, "quiver", text);
			}
			// "3003;3577*2"
			std::istringstream bag(k.raw(row, "bag"));
			for (std::string part; std::getline(bag, part, ';');) {
				const size_t star = part.find('*');
				const int count = star == std::string::npos ? 1 : std::atoi(part.c_str() + star + 1);
				if (count < 1 || count > 100) {
					k.fail(row, "bag", "count 1-100");
				}
				kit.bag.emplace_back(itemId(row, "bag", part.substr(0, star)), static_cast<uint16_t>(count));
			}
			residentKits_.push_back(std::move(kit));
		}
	} catch (const BotCsvError& e) {
		botlog::warn("[RESIDENT] no residents: {}", e.format());
		return e.format();
	}

	botresident::Surroundings around;
	for (const auto& [id, monster] : g_game().getMonsters()) {
		if (monster && monster->isHostile() && !monster->isSummon()) {
			around.hostile.push_back(cellOf(monster->getMasterPos()));
		}
	}
	for (const auto& npc : botcompat::npcList()) {
		if (npc) {
			around.npcs.push_back({ botCsvLower(npc->getName()), cellOf(npc->getMasterPos()) });
		}
	}
	for (const auto& [id, town] : g_game().map.towns.getTowns()) {
		if (town) {
			around.temples.push_back(cellOf(town->getTemplePosition()));
		}
	}
	std::unordered_map<uint64_t, botresident::TileFacts> known; // every tile is asked for many times
	residentSet_.build(wanted, around, [&](const Cell& c) {
		const auto [it, fresh] = known.try_emplace(botresident::keyOf(c));
		if (fresh) {
			it->second = residentTileFacts(c);
		}
		return it->second;
	});

	std::array<int32_t, botresident::ISLANDS> usable {};
	int32_t bad = 0;
	for (const auto& s : residentSet_.spots()) {
		if (s.area >= 0) {
			usable[static_cast<size_t>(s.spot.island)]++;
			continue;
		}
		bad++;
		botlog::warn("[RESIDENT] spot ({},{},{}) of {} '{}' is not used: {}", s.spot.pos.x, s.spot.pos.y, s.spot.pos.z, botresident::islandName(s.spot.island),
			s.spot.area, botresident::refusalText(s.refusal));
	}
	for (const auto& split : residentSet_.splits()) {
		botlog::warn("[RESIDENT] the spots of {} '{}' do not reach each other: {} separate areas", botresident::islandName(split.island), split.label, split.areas);
	}
	residentPlacesReady_ = true;
	std::string report = fmt::format("OK spots={}/{}/{} bad={} areas={} tiles={} hostile={} kits={} in {}ms", usable[0], usable[1], usable[2], bad,
		residentSet_.areas(), residentSet_.nodes().size(), around.hostile.size(), residentKits_.size(), (botMonoUs() - t0) / 1000);
	botlog::info("[RESIDENT] {}", report);
	return report;
}

bool BotEngine::takeResidentPlace(BotState& bot, Resident& r, int32_t area, ResidentAim aim, const std::function<bool(const Cell&)>& fits) {
	// Out of a fight it cannot enter a protection zone for a minute. (After a death it can.)
	const auto player = bot.getPlayer();
	const bool locked = player && player->isPzLocked() && bot.deathPauseUntil == 0;
	const auto& spots = residentSet_.spots();
	std::vector<int32_t> order;
	for (int32_t i = 0; i < static_cast<int32_t>(spots.size()); ++i) {
		const auto& s = spots[static_cast<size_t>(i)];
		if (s.area < 0 || s.spot.island != r.island || (area >= 0 && s.area != area) || (s.protectionZone ? locked : aim == ResidentAim::Safe)) {
			continue;
		}
		order.push_back(i);
	}
	// The first one in this order with a free tile: the closest for Safe, else any, the wanted kind before the others.
	for (size_t i = order.size(); i > 1; --i) {
		std::swap(order[i - 1], order[static_cast<size_t>(uniform_random(0, static_cast<int32_t>(i) - 1))]);
	}
	if (aim == ResidentAim::Safe) {
		std::ranges::sort(order, {}, [&, here = cellOf(bot.currentPos)](int32_t i) { return botresident::distance(spots[static_cast<size_t>(i)].spot.pos, here); });
	} else if (aim != ResidentAim::Any) {
		const auto kind = aim == ResidentAim::Street ? botresident::SpotKind::Street : botresident::SpotKind::Temple;
		std::ranges::partition(order, [&](int32_t i) { return spots[static_cast<size_t>(i)].spot.kind == kind; });
	}
	std::vector<Cell> places;
	for (const int32_t i : order) {
		places.clear();
		for (const Cell& c : spots[static_cast<size_t>(i)].places) {
			if (!(c == r.place) && residentSpots_.isFree(bot.guid, i, c) && (!fits || fits(c)) && isOpen(c)) {
				places.push_back(c);
			}
		}
		if (!places.empty()) {
			r.place = places[static_cast<size_t>(uniform_random(0, static_cast<int32_t>(places.size()) - 1))];
			residentSpots_.take(bot.guid, i, r.place);
			return true;
		}
	}
	return false;
}

// Is somebody looking at the tile, or about to?
bool BotEngine::residentSeen(const Cell& c) const {
	return s_inViewGuardOn && !currentAnchorPts_.empty() && inViewOf(positionOf(c), WAKE_VISIBLE_MARGIN).any;
}

// Enough awake residents around the players near `c` already, or no player near it at all.
bool BotEngine::residentCapReached(const Cell& c, uint32_t exceptGuid) const {
	const int32_t nearCap = botresident::wakeCapNear(static_cast<int32_t>(botDensityLimitNow(0, BOT_DENSITY_CAP_INNER_LIMIT_PCT)));
	const int32_t aroundCap = botresident::wakeCapAround(static_cast<int32_t>(botDensityLimitNow(1, BOT_DENSITY_CAP_MID_LIMIT_PCT)));
	bool inReach = false;
	for (const Position& anchor : currentAnchorPts_) {
		const int32_t d = botresident::distance(cellOf(anchor), c);
		if (d > botresident::AROUND_RADIUS) {
			continue;
		}
		inReach = true;
		int32_t close = 0, around = 0;
		for (const auto& [guid, r] : residents_) {
			const auto& other = bots_[guidToIndex_.at(guid)];
			if (guid == exceptGuid || !other.active || other.hibernated) {
				continue;
			}
			const int32_t away = botresident::distance(cellOf(anchor), cellOf(other.currentPos));
			close += away <= botresident::NEAR_RADIUS ? 1 : 0;
			around += away <= botresident::AROUND_RADIUS ? 1 : 0;
		}
		if (around >= aroundCap || (d <= botresident::NEAR_RADIUS && close >= nearCap)) {
			return true;
		}
	}
	return !inReach;
}

// ---- In and out of the world ---------------------------------------------------------------------------------------

// Puts the body of a logged-out or sleeping resident on its place, or on the start of its walk.
bool BotEngine::bodyForResident(BotState& bot, Resident& r) {
	std::shared_ptr<Player> player = bot.getPlayer();
	if (const auto pooled = hibernationPool_.find(bot.guid); pooled != hibernationPool_.end() && pooled->second) {
		player = pooled->second;
		hibernationPool_.erase(pooled);
		// The same steps as any wake from the pool (see wakeBot).
		player->setNotRemoved();
		player->clearTileParent();
		g_game().addPlayer(player);
		player->setOnline(true);
		if (!g_game().internalPlaceCreature(player, STAGING, false, true)) {
			g_game().removePlayer(player);
			player->setOnline(false);
			hibernationPool_[bot.guid] = player;
			return false;
		}
		g_game().addCreatureCheck(player);
		player->registerCreatureEvent("BotDeath");
		bot.playerRef = player;
	} else if (!player || player->isRemoved()) {
		player = materializePlayerFromDb(bot, true);
		if (!player) {
			return false;
		}
	}
	player->listWalkDir.clear();
	player->stopEventWalk();
	player->setFollowCreature(nullptr);
	player->setAttackedCreature(nullptr);
	player->setChaseMode(false); // in a fight it takes its own steps, see residentFightMove
	player->setDirection(static_cast<Direction>(uniform_random(DIRECTION_NORTH, DIRECTION_WEST)));
	player->health = player->getMaxHealth();
	player->mana = player->getMaxMana();
	enterResident(bot, r, player);

	bot.active = true;
	bot.state = BotAIState::RESIDENT;
	bot.wakeQuietTicks = static_cast<uint8_t>(uniform_random(1, 3));
	bot.deathPauseUntil = 0;
	r.lastHealth = player->getHealth();
	r.hurtMs = 0;
	r.nextTurnMs = OTSYS_TIME() + uniform_random(TURN_MIN_MS, TURN_MAX_MS);
	player->loginPosition = bot.currentPos;
	enableBotCastBroadcast(bot.guid, player);
	return true;
}

bool BotEngine::activateResident(BotState& bot) {
	Resident& r = residents_[bot.guid];
	if (r.rank == 0 || !residentPlacesReady_) {
		return false;
	}
	refreshAnchorsIfStale(1000);
	r.path.clear();
	r.strolls = 0;
	if (!takeResidentPlace(bot, r, -1, ResidentAim::Any, [this](const Cell& c) { return !residentSeen(c); })) {
		return false; // everything is in somebody's view: tried again on the next pass
	}
	if (!bodyForResident(bot, r)) {
		residentSpots_.release(bot.guid);
		return false;
	}
	const auto player = bot.getPlayer();
	bot.tickCounter = botInitialTickPhase(bot.guid);
	bot.activatedAt = 0;
	bot.verboseLog = false;
	syncBotLevel(bot, *player, "activate");
	bot.townId = botresident::islandTown(r.island);
	bot.townName = std::string(botresident::islandName(r.island));
	r.stayUntilMs = OTSYS_TIME() + stayFor();
	r.nextOfferMs = 0;
	equipResident(bot, r, player);
	botGuildOnlineSync(player, "activate");
	return true;
}

void BotEngine::logoutResident(BotState& bot, Resident& r) {
	// deactivateBot only takes a logged-in bot between two tasks, which is what a resident always is. Also for one
	// that was loaded but is not wanted at this hour: its body must leave the world.
	bot.active = true;
	bot.state = BotAIState::IDLE;
	r.path.clear();
	if (deactivateBot(bot.guid)) {
		residentSpots_.release(bot.guid);
	} else {
		bot.state = BotAIState::RESIDENT;
	}
}

// `asked` = by name (an admin, somebody who watches it): no limits. Everybody else only wakes it near a player, and
// not in front of him: when its place is in view it comes walking from out of sight.
bool BotEngine::wakeResident(BotState& bot, bool asked) {
	const auto found = residents_.find(bot.guid);
	if (found == residents_.end() || found->second.rank == 0 || !residentPlacesReady_) {
		return false;
	}
	Resident& r = found->second;
	const int64_t now = OTSYS_TIME();
	if (!asked) {
		if (now < r.nextOfferMs) {
			return false;
		}
		r.nextOfferMs = now + OFFER_EVERY_MS;
		refreshAnchorsIfStale(100);
	}
	r.path.clear();
	if ((residentSpots_.spotOf(bot.guid) < 0 || !isOpen(r.place)) && !takeResidentPlace(bot, r, -1, ResidentAim::Any, {})) {
		return false;
	}
	if (!asked) {
		if (residentCapReached(r.place, bot.guid)) {
			residentStats_.held++;
			return false;
		}
		if (!planEntrance(r)) {
			residentStats_.held++;
			return false;
		}
	}
	if (!bodyForResident(bot, r)) {
		r.path.clear();
		return false;
	}
	setBotHibernated(bot, false);
	const auto player = bot.getPlayer();
	syncBotLevel(bot, *player, "wake");
	botGuildOnlineSync(player, "wake");
	r.stayUntilMs = std::max(r.stayUntilMs, now + uniform_random(STAY_MIN_MS, STAY_MIN_MS * 4));
	residentStats_.wakes++;
	return true;
}

// The way to `place` from the closest tile out of everybody's sight, that tile first. Empty = there is none.
std::vector<Cell> BotEngine::hiddenWay(const Cell& place) const {
	auto way = residentSet_.findNearest(place, [this](const Cell& c) { return !isOpen(c); }, [this](const Cell& c) { return !residentSeen(c) && isOpen(c); });
	if (!way.empty()) {
		std::ranges::reverse(way);
		way.push_back(place);
	}
	return way;
}

// How it gets to its place without popping up in front of anybody. Somebody who has just arrived has not looked yet, so
// it was simply there; for everybody else it comes walking from out of sight. False = no such way.
bool BotEngine::planEntrance(Resident& r) const {
	r.path.clear();
	if (s_inViewGuardOn && !currentAnchorPts_.empty() && inViewOf(positionOf(r.place), WAKE_VISIBLE_MARGIN).stale) {
		r.path = hiddenWay(r.place);
		return !r.path.empty();
	}
	return true;
}

// An awake one that nobody sees goes to a place it cannot reach on foot, another floor for example.
bool BotEngine::fetchResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, const std::function<bool(const Cell&)>& fits) {
	const Cell before = r.place;
	const int32_t spotBefore = residentSpots_.spotOf(bot.guid);
	if (residentSeen(cellOf(bot.currentPos)) || !takeResidentPlace(bot, r, -1, ResidentAim::Any, fits)) {
		return false;
	}
	if (!planEntrance(r)) {
		residentSpots_.take(bot.guid, spotBefore, before);
		r.place = before;
		return false;
	}
	enterResident(bot, r, player);
	return true;
}

// Puts its body on its place, or on the start of its way there.
void BotEngine::enterResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player) {
	const Cell start = r.path.empty() ? r.place : r.path.front();
	if (!r.path.empty()) {
		r.path.erase(r.path.begin());
	}
	r.step = 0;
	r.greetAtMs = 0;
	r.byeAtMs = 0;
	r.blockedSinceMs = 0;
	BOT_TELEPORT(player, positionOf(start), false);
	bot.currentPos = player->getPosition();
	bot.lastPos = bot.currentPos;
	if (r.path.empty()) {
		faceResident(bot, r, player);
	}
}

// Towards its NPC, or the way its spot faces.
void BotEngine::faceResident(BotState& bot, const Resident& r, const std::shared_ptr<Player>& player) {
	const int32_t i = residentSpots_.spotOf(bot.guid);
	if (i < 0) {
		return;
	}
	const auto& s = residentSet_.spots()[static_cast<size_t>(i)];
	if (s.spot.kind == botresident::SpotKind::Npc) {
		const auto npc = npcAt(positionOf(r.place), s.npc);
		botMoveFaceCreature(bot, player, npc ? npc->getPosition() : positionOf(s.npc), "npc");
	} else if (s.spot.facing >= 0) {
		botTurn(player, static_cast<Direction>(s.spot.facing));
	}
}

// ---- Awake ---------------------------------------------------------------------------------------------------------

void BotEngine::tickResident(BotState& bot) {
	const uint64_t t0 = botMonoUs();
	const int64_t now = OTSYS_TIME();
	const auto player = bot.getPlayer();
	const auto found = residents_.find(bot.guid);
	if (!player || found == residents_.end()) {
		bot.active = false;
		bot.state = BotAIState::INACTIVE;
		return;
	}
	Resident& r = found->second;
	if (bot.deathPauseUntil > 0) {
		residentDeathStep(bot, r, now);
		return;
	}
	if (player->isRemoved()) {
		bot.active = false;
		bot.state = BotAIState::INACTIVE;
		return;
	}
	bot.lastPos = bot.currentPos;
	bot.currentPos = player->getPosition();
	if (!isFighting(bot)) {
		bot.state = BotAIState::RESIDENT;
		if (player->getAttackedCreature()) {
			player->setAttackedCreature(nullptr);
		}
	}
	syncBotLevel(bot, *player, "tick");
	if (player->getFollowCreature()) {
		player->setFollowCreature(nullptr);
	}
	tickTrade(bot); // declines a request
	if (residentFight(bot, r, player, now)) {
		residentStats_.awakeUs += botMonoUs() - t0;
		return;
	}
	guardResident(bot, r, player, now);
	const auto* node = residentSet_.at(cellOf(bot.currentPos));
	if (!node || residentSet_.islandOfArea(node->area) != r.island) {
		returnResident(bot, r, player);
	} else {
		r.offSet = false;
		if (r.path.empty()) {
			stayResident(bot, r, player, now);
		} else {
			stepResident(bot, r, player, now);
		}
	}
	residentStats_.awakeUs += botMonoUs() - t0;
}

// One second after a death it appears on a free place of its island, like a player at the temple.
void BotEngine::residentDeathStep(BotState& bot, Resident& r, int64_t now) {
	if (now < bot.deathPauseUntil) {
		return;
	}
	const auto dying = dyingBots_.find(bot.guid);
	if (dying == dyingBots_.end()) {
		bot.deathPauseUntil = 0;
		return;
	}
	const auto player = dying->second;
	r.path.clear();
	if (player && !takeResidentPlace(bot, r, -1, ResidentAim::Temple, {})) {
		bot.deathPauseUntil = now + 1000;
		return;
	}
	if (player) {
		player->loginPosition = positionOf(r.place);
		player->health = player->getMaxHealth();
		player->mana = player->getMaxMana();
		if (!player->spawn()) {
			bot.deathPauseUntil = now + 1000;
			return;
		}
		g_game().addCreatureHealth(player);
		g_game().addMagicEffect(player->getPosition(), CONST_ME_TELEPORT);
		bot.currentPos = player->getPosition();
		bot.lastPos = bot.currentPos;
		r.lastHealth = player->getHealth();
	}
	dyingBots_.erase(dying);
	bot.deathPauseUntil = 0;
	bot.state = BotAIState::RESIDENT;
	r.hurtMs = 0;
	r.stayUntilMs = now + uniform_random(10000, 60000);
	residentStats_.deaths++;
	botlog::debug("[RESIDENT] '{}' died and is back at ({},{},{})", bot.name, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
}

bool BotEngine::residentStepOpen(const std::shared_ptr<Player>& player, const Cell& to) const {
	const auto& tile = g_game().map.getTile(positionOf(to));
	return tile && isOpen(to) && tile->queryAdd(0, player, 1, 0) == RETURNVALUE_NOERROR;
}

// Sends it to another place of its area. False = it stays where it is.
bool BotEngine::sendResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, ResidentAim aim, const std::function<bool(const Cell&)>& fits) {
	const Cell here = cellOf(player->getPosition());
	const auto* node = residentSet_.at(here);
	if (!node || !takeResidentPlace(bot, r, node->area, aim, fits)) {
		return false;
	}
	return walkResident(bot, r, player);
}

// Plans the walk to its place.
bool BotEngine::walkResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player) {
	const int64_t now = OTSYS_TIME();
	r.greetAtMs = 0;
	r.step = 0;
	r.blockedSinceMs = 0;
	const bool locked = player->isPzLocked();
	r.path = residentSet_.findPath(cellOf(player->getPosition()), r.place, [&](const Cell& c) {
		const auto closed = residentClosed_.find(botresident::keyOf(c));
		return (closed != residentClosed_.end() && now < closed->second) || !isOpen(c) || (locked && residentSet_.at(c)->protectionZone);
	});
	if (r.path.empty()) {
		return false;
	}
	residentStats_.moves++;
	if (r.byeAtMs != 0) { // leaves in the middle of a talk
		r.byeAtMs = 0;
		sayByeResident(bot, player);
	}
	return true;
}

// Only when the NPC still listens: not every greeting gets an answer.
void BotEngine::sayByeResident(BotState& bot, const std::shared_ptr<Player>& player) {
	for (const auto& creature : Spectators().find<Npc>(player->getPosition(), false, 7, 7, 7, 7)) {
		if (const auto& npc = creature->getNpc(); npc && npc->isInteractingWithPlayer(player->getID())) {
			botSayToNpc(player, "bye");
			return;
		}
	}
}

void BotEngine::stepResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, int64_t now) {
	if (!player->listWalkDir.empty()) {
		return; // a step is on its way
	}
	const Cell here = cellOf(bot.currentPos);
	if (r.step < r.path.size() && here == r.path[r.step]) {
		r.step++;
		r.blockedSinceMs = 0;
	}
	if (r.step >= r.path.size()) {
		arriveResident(bot, r, player, now);
		return;
	}
	const Cell next = r.path[r.step];
	if (botresident::distance(here, next) != 1) { // pushed off its way
		if (!walkResident(bot, r, player)) {
			r.stayUntilMs = now + uniform_random(1000, 4000);
		}
		return;
	}
	if (!residentStepOpen(player, next)) {
		if (r.blockedSinceMs == 0) {
			r.blockedSinceMs = now;
		} else if (now - r.blockedSinceMs >= BLOCKED_MS) {
			if (const auto& tile = g_game().map.getTile(positionOf(next)); tile && tile->getCreatureCount() == 0 && !player->isPzLocked()) {
				residentClosed_[botresident::keyOf(next)] = now + CLOSED_MS; // a thing, not a person
			}
			r.path.clear();
			r.stayUntilMs = now; // somewhere else then
		}
		return;
	}
	player->startAutoWalk({ getDirectionTo(positionOf(here), positionOf(next)) }, false);
}

void BotEngine::arriveResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, int64_t now) {
	r.path.clear();
	r.step = 0;
	r.stayUntilMs = now + (r.strolls > 0 ? uniform_random(STROLL_MIN_MS, STROLL_MAX_MS) : stayFor());
	r.nextTurnMs = now + uniform_random(TURN_MIN_MS, TURN_MAX_MS);
	const int32_t i = residentSpots_.spotOf(bot.guid);
	if (i < 0) {
		return;
	}
	faceResident(bot, r, player);
	if (residentSet_.spots()[static_cast<size_t>(i)].spot.talk == botresident::Talk::Hi) {
		r.greetAtMs = now + uniform_random(600, 1800);
	}
}

void BotEngine::stayResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, int64_t now) {
	if (!player->listWalkDir.empty()) {
		return;
	}
	if (r.greetAtMs != 0) {
		if (now < r.greetAtMs) {
			return;
		}
		r.greetAtMs = 0;
		const int32_t i = residentSpots_.spotOf(bot.guid);
		const bool attacked = r.hurtMs != 0 && now - r.hurtMs < HEAL_AFTER_MS;
		if (const auto npc = i >= 0 && !attacked ? npcAt(bot.currentPos, residentSet_.spots()[static_cast<size_t>(i)].npc) : nullptr;
		    npc && botresident::distance(cellOf(npc->getPosition()), cellOf(bot.currentPos)) <= botresident::TALK_DISTANCE) {
			botMoveFaceCreature(bot, player, npc->getPosition(), "npc");
			greetVisitedNpc(bot, player, npc->getName());
			residentStats_.greets++;
			r.byeAtMs = now + uniform_random(8000, 25000);
		}
		return;
	}
	if (r.byeAtMs != 0) {
		if (now < r.byeAtMs) {
			return;
		}
		r.byeAtMs = 0;
		sayByeResident(bot, player);
		return;
	}
	if (!(cellOf(bot.currentPos) == r.place)) { // pushed away while it stood
		if (walkResident(bot, r, player) || sendResident(bot, r, player, ResidentAim::Any, {})) {
			return;
		}
	}
	if (now >= r.stayUntilMs) {
		if (r.strolls > 0) {
			r.strolls--;
		} else if (uniform_random(1, 3) == 1) {
			r.strolls = uniform_random(2, 4);
		}
		if (!sendResident(bot, r, player, r.strolls > 0 ? ResidentAim::Street : ResidentAim::Any, {})) {
			r.stayUntilMs = now + uniform_random(STAY_MIN_MS, STAY_MIN_MS * 2);
		}
		return;
	}
	if (now >= r.nextTurnMs) {
		r.nextTurnMs = now + uniform_random(TURN_MIN_MS, TURN_MAX_MS);
		botTurn(player, static_cast<Direction>(uniform_random(DIRECTION_NORTH, DIRECTION_WEST)));
	}
}

// It stands on a tile it should not be on: somebody pushed or teleported it. One step back if that is enough, else it
// waits until nobody looks.
void BotEngine::returnResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player) {
	const Cell here = cellOf(bot.currentPos);
	r.path.clear();
	r.greetAtMs = 0;
	if (!r.offSet) {
		r.offSet = true;
		residentStats_.offSet++;
		botlog::debug("[RESIDENT] '{}' is off its area at ({},{},{})", bot.name, here.x, here.y, here.z);
	}
	if (!player->listWalkDir.empty()) {
		return;
	}
	for (const Cell& step : botresident::NEIGHBOURS) {
		const Cell next { here.x + step.x, here.y + step.y, here.z };
		const auto* node = residentSet_.at(next);
		if (node && residentSet_.islandOfArea(node->area) == r.island && residentStepOpen(player, next)) {
			player->startAutoWalk({ getDirectionTo(positionOf(here), positionOf(next)) }, false);
			return;
		}
	}
	refreshAnchorsIfStale(1000);
	if (residentSeen(here) || !takeResidentPlace(bot, r, -1, ResidentAim::Any, [this](const Cell& c) { return !residentSeen(c); })) {
		return;
	}
	BOT_TELEPORT(player, positionOf(r.place), false);
	bot.currentPos = player->getPosition();
	residentStats_.placed++;
	botlog::debug("[RESIDENT] '{}' was put back to ({},{},{})", bot.name, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
}

// ---- Attacked by a player ------------------------------------------------------------------------------------------

// True while the fight lasts. Who started it, what it does about it, its spells and its healing: the code of every other
// bot. Its own are the steps, which stay on the checked tiles, and that it does not follow anybody who leaves.
bool BotEngine::residentFight(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, int64_t now) {
	const bool before = isFighting(bot);
	const uint32_t ignoredBefore = bot.ignoredAttackerId;
	if (!before && now < r.nextFoeMs) {
		return false;
	}
	r.nextFoeMs = now + FOE_LOOK_MS;
	doSelfDefense(bot);
	if (!before && (isFighting(bot) || (bot.ignoredAttackerId != 0 && ignoredBefore == 0))) {
		const bool fights = bot.state == BotAIState::COMBAT;
		(fights ? residentStats_.fights : isFighting(bot) ? residentStats_.flees : residentStats_.ignores)++;
		const auto foe = g_game().getCreatureByID(isFighting(bot) ? bot.attackerId : bot.ignoredAttackerId);
		botlog::debug("[RESIDENT] '{}' (level {}) is attacked by '{}': {}", bot.name, bot.cachedLevel, foe ? foe->getName() : "?",
			fights ? "fights" : isFighting(bot) ? "flees" : "ignores it");
	}
	if (!isFighting(bot)) {
		if (before) {
			endResidentFight(bot);
		}
		return false;
	}
	if (!before) {
		r.fightAt = cellOf(bot.currentPos);
		r.foeGoneMs = 0;
		r.nextEscapeMs = 0;
		r.path.clear();
	}
	const auto foe = g_game().getCreatureByID(bot.attackerId);
	const bool inSight = foe && !foe->isRemoved() && botresident::distance(cellOf(foe->getPosition()), cellOf(bot.currentPos)) <= botflee::VIEW_RANGE
		&& foe->getPosition().z == bot.currentPos.z;
	if (inSight) {
		r.foeGoneMs = 0;
	} else if (r.foeGoneMs == 0) {
		r.foeGoneMs = now;
	} else if (now - r.foeGoneMs >= FOE_GONE_MS) {
		endResidentFight(bot);
		return false;
	}
	if (bot.state == BotAIState::COMBAT) {
		doCombat(bot);
	} else {
		doFleeing(bot);
	}
	if (!isFighting(bot)) { // it ended just now
		endResidentFight(bot);
		return false;
	}
	const auto* node = residentSet_.at(cellOf(bot.currentPos));
	if (!node || residentSet_.islandOfArea(node->area) != r.island) {
		returnResident(bot, r, player);
	} else if (!r.path.empty()) {
		stepResident(bot, r, player, now);
	}
	return true;
}

// Back to its own life: no hunt, no way back to the depot, no loot.
void BotEngine::endResidentFight(BotState& bot) {
	const int64_t now = OTSYS_TIME();
	if (isFighting(bot)) {
		exitCombat(bot);
	}
	s_returnPos.erase(bot.guid);
	s_returnStartTime.erase(bot.guid);
	bot.state = BotAIState::RESIDENT;
	const auto found = residents_.find(bot.guid);
	if (found == residents_.end()) {
		return;
	}
	Resident& r = found->second;
	r.path.clear();
	r.greetAtMs = 0;
	r.byeAtMs = 0;
	r.foeGoneMs = 0;
	r.stayUntilMs = now + uniform_random(STROLL_MIN_MS, STAY_MIN_MS);
	botlog::debug("[RESIDENT] '{}' is done with the fight at ({},{},{}) hp={}% skull={}", bot.name, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
		bot.getPlayer() ? bot.getPlayer()->getHealth() * 100 / std::max(1, bot.getPlayer()->getMaxHealth()) : 0,
		bot.getPlayer() ? static_cast<int>(bot.getPlayer()->getSkull()) : 0);
	if (const auto player = bot.getPlayer(); player && !player->isRemoved() && player->isPzLocked()) {
		sendResident(bot, r, player, ResidentAim::Any, {}); // its place may be in a protection zone
	}
}

// Its steps in a fight: close enough to hit, on its own tiles, a few tiles from where it began.
void BotEngine::residentFightMove(BotState& bot, const std::shared_ptr<Creature>& target) {
	const auto player = bot.getPlayer();
	const auto found = residents_.find(bot.guid);
	if (!player || !target || found == residents_.end() || !player->listWalkDir.empty()) {
		return;
	}
	const Cell here = cellOf(player->getPosition());
	const Cell foe = cellOf(target->getPosition());
	if (foe.z != here.z) {
		return;
	}
	const int32_t keep = getPvpKeepDistance(getBaseVocation(bot.vocationId));
	const botnav::HoldBand band = keep > 0 ? getHoldBand(bot, keep) : botnav::HoldBand {};
	const auto good = [&](const Cell& c) {
		return band.contains(botresident::distance(c, foe)) && g_game().map.isSightClear(positionOf(c), positionOf(foe), true);
	};
	if (good(here) && uniform_random(1, 8) != 1) {
		return; // now and then a step to the side, like the others
	}
	const auto closed = [&](const Cell& c) {
		return botresident::distance(c, found->second.fightAt) > botresident::FIGHT_LEASH || residentSet_.at(c)->protectionZone || !isOpen(c);
	};
	const auto way = residentSet_.findNearest(here, closed, [&](const Cell& c) { return !closed(c) && good(c); });
	if (!way.empty() && residentStepOpen(player, way.front())) {
		player->startAutoWalk({ getDirectionTo(positionOf(here), positionOf(way.front())) }, false);
	}
}

// To the closest protection zone of its area. Without one, or locked out of it: away from him.
void BotEngine::residentFlee(BotState& bot, const std::shared_ptr<Creature>& attacker) {
	const auto player = bot.getPlayer();
	const auto found = residents_.find(bot.guid);
	const int64_t now = OTSYS_TIME();
	if (!player || !attacker || found == residents_.end() || !found->second.path.empty() || now < found->second.nextEscapeMs) {
		return;
	}
	Resident& r = found->second;
	r.nextEscapeMs = now + 1500;
	const Cell foe = cellOf(attacker->getPosition());
	const auto away = [&](const Cell& c) {
		return botresident::distance(c, foe) >= botresident::FLEE_DISTANCE;
	};
	if (sendResident(bot, r, player, ResidentAim::Safe, {}) || sendResident(bot, r, player, ResidentAim::Any, away)) {
		residentStats_.escapes++;
	}
}

// Health, and what to do when a monster is after it: into a protection zone of its area if there is one. It never
// fights a monster.
void BotEngine::guardResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, int64_t now) {
	if (now < r.nextLookMs) {
		return;
	}
	r.nextLookMs = now + LOOK_EVERY_MS;
	if (player->getHealth() < r.lastHealth) {
		r.hurtMs = now;
	} else if (player->getHealth() < player->getMaxHealth() && now - r.hurtMs >= HEAL_AFTER_MS) {
		player->changeHealth(std::max<int32_t>(1, player->getMaxHealth() / 200));
	}
	if (now - r.hurtMs >= HEAL_AFTER_MS && player->getMana() < player->getMaxMana()) {
		player->changeMana(std::max<int32_t>(1, player->getMaxMana() / 200));
	}
	r.lastHealth = player->getHealth();
	const auto& tile = player->getTile();
	if (!tile || tile->hasFlag(TILESTATE_PROTECTIONZONE) || now < r.nextEscapeMs) {
		return;
	}
	bool hunted = r.hurtMs != 0 && now - r.hurtMs < 2000 && bot.ignoredAttackerId == 0;
	std::vector<Cell> monsters;
	for (const auto& creature : Spectators().find<Creature>(bot.currentPos, false, 7, 7, 5, 5)) {
		if (!creature || creature == player) {
			continue;
		}
		hunted = hunted || (!creature->getPlayer() && creature->getAttackedCreature() == player);
		if (const auto& monster = creature->getMonster(); monster && monster->isHostile()) {
			monsters.push_back(cellOf(creature->getPosition()));
		}
	}
	const bool monsterNext = std::ranges::any_of(monsters, [&](const Cell& m) { return botresident::distance(m, cellOf(bot.currentPos)) <= 1; });
	if (!hunted && !monsterNext) {
		return;
	}
	r.nextEscapeMs = now + (hunted ? 8000 : 3000);
	const auto away = [&](const Cell& c) {
		return std::ranges::none_of(monsters, [&](const Cell& m) { return botresident::distance(m, c) <= 2; });
	};
	if (sendResident(bot, r, player, ResidentAim::Safe, {}) || (monsterNext && sendResident(bot, r, player, ResidentAim::Any, away))) {
		residentStats_.escapes++;
	}
}

// ---- Asleep --------------------------------------------------------------------------------------------------------

void BotEngine::virtualTickResident(BotState& bot, int64_t now) {
	const auto found = residents_.find(bot.guid);
	if (found == residents_.end() || !residentPlacesReady_) {
		return;
	}
	const uint64_t t0 = botMonoUs();
	Resident& r = found->second;
	if (isFighting(bot)) { // no way here is known; it must not wake up in a fight that is long over
		endResidentFight(bot);
	}
	bot.state = BotAIState::RESIDENT;
	bot.deathPauseUntil = 0;
	if (r.greetAtMs != 0 || r.byeAtMs != 0 || !r.path.empty()) { // fell asleep on the way or in a talk
		r.greetAtMs = 0;
		r.byeAtMs = 0;
		r.path.clear();
	}
	if (now >= r.stayUntilMs || residentSpots_.spotOf(bot.guid) < 0) {
		takeResidentPlace(bot, r, -1, ResidentAim::Any, {});
		r.strolls = 0;
		r.stayUntilMs = now + stayFor();
	}
	bot.currentPos = positionOf(r.place);
	bot.lastPos = bot.currentPos;
	residentStats_.asleepUs += botMonoUs() - t0;
}

// ---- Once a second -------------------------------------------------------------------------------------------------

void BotEngine::tickResidents(int64_t now) {
	if (residents_.empty() || !residentPlacesReady_ || now < residentPassMs_) {
		return;
	}
	residentPassMs_ = now + 1000;
	const uint64_t t0 = botMonoUs();
	if (now >= residentPopulationMs_) {
		residentPopulationMs_ = now + (tickResidentPopulation() ? 1000 : POPULATION_EVERY_MS);
	}
	tickResidentGuests(now);
	std::erase_if(residentClosed_, [now](const auto& entry) { return now >= entry.second; });
	residentStats_.passUs += botMonoUs() - t0;
	if (residentSummaryMs_ == 0) {
		residentSummaryMs_ = now + 60000;
	} else if (now >= residentSummaryMs_) {
		residentSummaryMs_ = now + 60000;
		botlog::debug("[RESIDENT] 60s {}", residentReport());
		residentStats_ = {};
	}
}

// Who is online: the first ones by rank, all of them or as many as the time of day says. Their own count, so neither
// they nor the other bots take a place from each other. True = somebody still has to log in or out.
bool BotEngine::tickResidentPopulation() {
	if (!schedulerEnabled_) {
		return false;
	}
	bool pending = false;
	const bool timeOfDay = g_configManager().getBoolean(BOT_POPULATION_TIME_OF_DAY);
	const int32_t hourPct = timeOfDay ? botPopulationTarget(countTotalBots()).pct : 100;
	refreshAnchorsIfStale(1000);
	for (const Island island : botresident::ALL_ISLANDS) {
		int32_t logins = 0;
		std::vector<std::pair<int32_t, uint32_t>> ranks;
		for (const auto& [guid, r] : residents_) {
			if (r.island == island && r.rank > 0) {
				ranks.emplace_back(r.rank, guid);
			}
		}
		std::ranges::sort(ranks);
		const int32_t target = botresident::activeTarget(static_cast<int32_t>(ranks.size()), timeOfDay, hourPct);
		for (int32_t i = 0; i < static_cast<int32_t>(ranks.size()); ++i) {
			const uint32_t guid = ranks[static_cast<size_t>(i)].second;
			BotState& bot = bots_[guidToIndex_.at(guid)];
			if (i < target) {
				pending |= !bot.active;
				if (!bot.active && logins < LOGINS_PER_PASS && !dyingBots_.contains(guid) && activateBot(guid)) {
					logins++; // one that cannot log in takes no place from the others
				}
				continue;
			}
			const auto player = bot.getPlayer();
			const bool body = player && !player->isRemoved();
			if ((!bot.active && !body) || dyingBots_.contains(guid) || s_debugPinned.contains(guid)) {
				continue;
			}
			if (isFighting(bot)) {
				continue; // when it is over
			}
			if (!bot.hibernated && bot.active && (residentSeen(cellOf(bot.currentPos)) || (player && player->getCastViewerCount() > 0))) {
				continue; // not in front of anybody
			}
			pending = true;
			logoutResident(bot, residents_[guid]);
		}
	}
	return pending;
}

// Company for a player on the island: now and then somebody walks into view, from another corner of the area, or from
// out of sight when it slept or stood somewhere else on the island.
void BotEngine::tickResidentGuests(int64_t now) {
	if (currentAnchorPts_.empty()) { // refreshed with the population then
		return;
	}
	refreshAnchorsIfStale(1000);
	for (size_t a = 0; a < currentAnchorPts_.size(); ++a) {
		const Position anchor = currentAnchorPts_[a];
		Island island {};
		if (!residentSet_.nearIsland(cellOf(anchor), botresident::ROAM_RADIUS, island)) {
			continue;
		}
		int64_t& next = residentGuestMs_[static_cast<size_t>(island)];
		if (now < next) {
			continue;
		}
		next = now + uniform_random(5000, 15000);
		const auto inView = [&](const Cell& c) {
			return botVisibleFrom(anchor, positionOf(c), 0);
		};
		int32_t company = 0;
		std::vector<uint32_t> awake, asleep;
		for (const auto& [guid, r] : residents_) {
			const BotState& bot = bots_[guidToIndex_.at(guid)];
			if (r.island != island || !bot.active || bot.aiPaused || bot.deathPauseUntil > 0) {
				continue;
			}
			if (bot.hibernated) {
				asleep.push_back(guid);
			} else if (inView(cellOf(bot.currentPos)) || (!r.path.empty() && inView(r.place))) {
				company++;
			} else if (r.path.empty()) {
				awake.push_back(guid);
			}
		}
		if (company >= botresident::wakeCapNear(static_cast<int32_t>(botDensityLimitNow(0, BOT_DENSITY_CAP_INNER_LIMIT_PCT)))) {
			continue;
		}
		const auto shuffle = [](std::vector<uint32_t>& guids) {
			for (size_t i = guids.size(); i > 1; --i) {
				std::swap(guids[i - 1], guids[static_cast<size_t>(uniform_random(0, static_cast<int32_t>(i) - 1))]);
			}
		};
		shuffle(awake);
		shuffle(asleep);
		bool sent = false;
		for (const uint32_t guid : awake) {
			BotState& bot = bots_[guidToIndex_.at(guid)];
			const auto player = bot.getPlayer();
			if (player && !player->isRemoved() && player->getCastViewerCount() == 0 && sendResident(bot, residents_[guid], player, ResidentAim::Any, inView)) {
				sent = true;
				break;
			}
		}
		if (!sent) {
			asleep.resize(std::min<size_t>(asleep.size(), 3));
			for (const uint32_t guid : asleep) {
				BotState& bot = bots_[guidToIndex_.at(guid)];
				Resident& r = residents_[guid];
				if (!takeResidentPlace(bot, r, -1, ResidentAim::Any, inView)) {
					break; // nothing free in view
				}
				bot.currentPos = positionOf(r.place);
				r.nextOfferMs = 0;
				if (wakeBot(guid)) {
					sent = true;
					break;
				}
			}
		}
		for (size_t i = 0; i < std::min<size_t>(awake.size(), 3) && !sent; ++i) {
			BotState& bot = bots_[guidToIndex_.at(awake[i])];
			const auto player = bot.getPlayer();
			sent = player && !player->isRemoved() && player->getCastViewerCount() == 0 && !s_debugPinned.contains(bot.guid)
				&& fetchResident(bot, residents_[awake[i]], player, inView);
		}
		residentStats_.guests += sent ? 1 : 0;
	}
}

// ---- What they wear ------------------------------------------------------------------------------------------------

// Only what differs is replaced, so an equipped resident comes back from the database exactly as it left.
void BotEngine::equipResident(BotState& bot, const Resident& r, const std::shared_ptr<Player>& player) {
	const int32_t vocation = player->getVocationId() == 0 ? 0 : getBaseVocation(static_cast<uint8_t>(player->getVocationId()));
	const auto level = static_cast<int32_t>(player->getLevel());
	std::vector<const ResidentKit*> kits;
	for (const auto& kit : residentKits_) {
		if (kit.island == r.island && kit.vocation == vocation && level >= kit.levelMin && level <= kit.levelMax) {
			kits.push_back(&kit);
		}
	}
	if (kits.empty()) {
		botlog::warn("[RESIDENT] no equipment for '{}': {} vocation {} level {}", bot.name, botresident::islandName(r.island), vocation, level);
		return;
	}
	const ResidentKit& kit = *kits[static_cast<size_t>(r.rank) % kits.size()];
	using Goods = std::vector<std::pair<uint16_t, uint16_t>>;
	const auto fill = [&](const std::shared_ptr<Container>& container, Goods wanted) {
		if (!container) {
			return false;
		}
		Goods has;
		for (const auto& item : container->getItemList()) {
			has.emplace_back(item->getID(), item->getItemCount());
		}
		std::ranges::sort(has);
		std::ranges::sort(wanted);
		if (has == wanted) {
			return false;
		}
		const ItemDeque old = container->getItemList(); // a copy: an item that stays must not keep us here
		for (const auto& item : old) {
			g_game().internalRemoveItem(item);
		}
		for (const auto& [id, count] : wanted) {
			g_game().internalAddItem(container, Item::CreateItem(id, count), INDEX_WHEREEVER);
		}
		return true;
	};

	bool changed = false;
	for (const Slots_t slot : { CONST_SLOT_HEAD, CONST_SLOT_NECKLACE, CONST_SLOT_BACKPACK, CONST_SLOT_ARMOR, CONST_SLOT_RIGHT, CONST_SLOT_LEFT, CONST_SLOT_LEGS, CONST_SLOT_FEET, CONST_SLOT_RING, CONST_SLOT_AMMO }) {
		const auto worn = std::ranges::find(kit.worn, slot, &std::pair<Slots_t, uint16_t>::first);
		const uint16_t wanted = worn == kit.worn.end() ? 0 : worn->second;
		const auto existing = player->getInventoryItem(slot);
		if ((existing ? existing->getID() : 0) == wanted) {
			continue;
		}
		if (existing) {
			g_game().internalRemoveItem(existing);
		}
		if (wanted != 0) {
			player->addThing(static_cast<int32_t>(slot), Item::CreateItem(wanted, 1));
			if (const auto placed = player->getInventoryItem(slot); !placed || placed->getID() != wanted) {
				botlog::warn("[RESIDENT] item {} does not go into slot {} of '{}'", wanted, static_cast<int>(slot), bot.name);
			}
		}
		changed = true;
	}
	if (const auto quiver = player->getInventoryItem(CONST_SLOT_RIGHT); quiver && quiver->isQuiver() && kit.ammo != 0) {
		changed |= fill(quiver->getContainer(), { { kit.ammo, 100 } });
	}
	if (const auto backpack = player->getInventoryItem(CONST_SLOT_BACKPACK)) {
		changed |= fill(backpack->getContainer(), kit.bag);
	}
	if (changed) {
		g_saveManager().savePlayer(player);
		botlog::debug("[RESIDENT] equipped '{}' ({} vocation {} level {})", bot.name, botresident::islandName(r.island), vocation, level);
	}
}

// ---- Commands ------------------------------------------------------------------------------------------------------

std::string BotEngine::residentReport() const {
	std::string out;
	for (const Island island : botresident::ALL_ISLANDS) {
		int32_t loaded = 0, active = 0, awake = 0;
		for (const auto& [guid, r] : residents_) {
			const BotState& bot = bots_[guidToIndex_.at(guid)];
			if (r.island == island) {
				loaded++;
				active += bot.active ? 1 : 0;
				awake += bot.active && !bot.hibernated ? 1 : 0;
			}
		}
		out += fmt::format("{}={}/{}/{} ", botresident::islandName(island), awake, active, loaded);
	}
	const auto& st = residentStats_;
	return out + fmt::format("(awake/online/loaded) wakes={} held={} guests={} moves={} greets={} escapes={} deaths={} attacked[fights={} flees={} ignores={}] offSet={} placed={} ms[awake={:.1f} asleep={:.1f} pass={:.1f}]",
		st.wakes, st.held, st.guests, st.moves, st.greets, st.escapes, st.deaths, st.fights, st.flees, st.ignores, st.offSet, st.placed, st.awakeUs / 1000.0, st.asleepUs / 1000.0, st.passUs / 1000.0);
}

// What a resident would do for an admin is little: everything that sends a bot somewhere is refused.
bool BotEngine::refusesResidentCommand(const std::string& botName, const std::string& command) const {
	const auto bot = std::ranges::find_if(bots_, [&](const BotState& b) { return b.resident && b.name == botName; });
	if (bot == bots_.end()) {
		return false;
	}
	static const std::array<std::string_view, 16> s_allowed { "status", "info", "pos", "why", "hibernate", "wake", "pin", "debug", "log", "verbose",
		"active", "inactive", "testdie", "testhp", "aipause", "scan" };
	const std::string_view head = std::string_view(command).substr(0, command.find(' '));
	return std::ranges::find(s_allowed, head) == s_allowed.end();
}

std::string BotEngine::residentCommand(const std::string& args) {
	const size_t space = args.find(' ');
	const std::string sub = args.substr(0, space);
	const std::string rest = space == std::string::npos ? std::string() : args.substr(space + 1);
	// From bot_residents.lua, before it loads the first one: whose characters are residents.
	if (sub == "account") {
		if (!residents_.empty()) {
			return "they are here already, on their spots: the files are read at the start and after a reload";
		}
		residentAccountId_ = static_cast<uint32_t>(std::max(0, std::atoi(rest.c_str())));
		if (residentAccountId_ == 0) {
			return "usage: resident account <id>";
		}
		return loadResidentData();
	}
	// Its other question: how many per island, and who they are. One answer for Lua and engine.
	if (sub == "plan") {
		std::string levels, rare;
		for (int32_t rank = 1; rank <= botresident::RANKS; ++rank) {
			levels += fmt::format("{}{}", rank > 1 ? "," : "", botresident::levelOfRank(rank));
		}
		for (const Island island : botresident::ALL_ISLANDS) {
			rare += fmt::format("{}{}:{}-{}", rare.empty() ? "" : ",", botresident::islandTown(island), botresident::RARE_LEVEL_MIN, botresident::rareLevelMax(island));
		}
		return fmt::format("count={} levels={} rare={}",
			botresident::countPerIsland(std::atoi(rest.c_str()), static_cast<int32_t>(g_configManager().getNumber(BOT_ROOKSTAYERS_PCT))), levels, rare);
	}
	if (sub == "list" || sub == "check") {
		std::string out;
		int32_t off = 0, online = 0;
		for (const auto& [guid, r] : residents_) {
			const BotState& bot = bots_[guidToIndex_.at(guid)];
			const auto player = bot.hibernated ? nullptr : bot.getPlayer();
			const Position at = player ? player->getPosition() : bot.currentPos;
			const auto* node = residentSet_.at(cellOf(at));
			const bool right = node && residentSet_.islandOfArea(node->area) == r.island;
			online += bot.active ? 1 : 0;
			off += bot.active && !right ? 1 : 0;
			if (sub == "check" ? bot.active && !right : rest.empty() || rest == botresident::islandName(r.island)) {
				out += fmt::format("{}|{}|{}|{}|{}|{},{},{}|{}|{}\n", bot.name, guid, botresident::islandName(r.island), r.rank, bot.cachedLevel, at.x, at.y, at.z,
					!bot.active ? "offline" : (bot.hibernated ? "asleep" : (r.path.empty() ? "stands" : "walks")), right ? "ok" : "OFF");
			}
		}
		return sub == "check" ? fmt::format("online={} off={}\n{}", online, off, out) : out;
	}
	if (sub == "put") { // test: `resident put <name>;<x>,<y>,<z>`
		const size_t semi = rest.find(';');
		int x = 0, y = 0, z = 0;
		if (semi == std::string::npos || std::sscanf(rest.c_str() + semi + 1, "%d,%d,%d", &x, &y, &z) != 3) {
			return "usage: resident put <name>;<x>,<y>,<z>";
		}
		for (auto& bot : bots_) {
			const auto player = bot.getPlayer();
			if (bot.resident && bot.name == rest.substr(0, semi) && player && !player->isRemoved()) {
				const auto result = g_game().internalTeleport(player, positionOf({ x, y, z }), false);
				return fmt::format("'{}' is at ({},{},{}) ret={}", bot.name, player->getPosition().x, player->getPosition().y, player->getPosition().z, static_cast<int>(result));
			}
		}
		return "no such awake resident";
	}
	if (sub.empty() || sub == "status") {
		return fmt::format("account={} spots={} areas={} {}", residentAccountId_, residentSet_.spots().size(), residentSet_.areas(), residentReport());
	}
	return "usage: /cavebot resident [status|list [island]|check]";
}
