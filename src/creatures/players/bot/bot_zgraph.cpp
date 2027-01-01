/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_zgraph.cpp — TRUE MULTI-FLOOR pathfinding: whole-map portal graph +
// z-route planner (engine side of bot_zcore.hpp).
//
// New Phase-12 module in the SAME libbot_engine.so (hot-reload unchanged).
//
// The graph is built once per engine load (loadHuntData) by sweeping the map's
// SECTOR grid and classifying every column WITHOUT materializing tiles:
//   - already-materialized tiles are read via Floor::getTile (exact TILESTATE
//     flags + live items),
//   - everything else is read via Floor::getTileCache (BasicTile) and
//     classified through ItemType (floorChange flags, ladder/rope/sewer/shovel
//     ids, teleport destinations stored in BasicItem.destX/Y/Z).
// This matters: Map::getTile() materializes tiles from the BasicTile cache
// (mapcache.cpp getOrCreateTileFromCache) — a naive whole-map getTile sweep
// would inflate RAM by hundreds of MB. The sector walk touches no caches.
//
// Landing positions replicate the REAL mechanics:
//   - flag transitions: Tile::queryDestination (tile.cpp:932) replica,
//     including the SOUTH_ALT/EAST_ALT offset-tile checks that the old (dead)
//     computeFloorChangeDest got wrong,
//   - ladders/rope spots: Position:moveUpstairs() (z-1, prefer SOUTH, else
//     scan neighbours),
//   - sewers/shovel holes: z+1 with the same snap,
//   - teleports: the item's explicit destination.
// Every landing is validated walkable (live-or-cache) before the portal is
// admitted; planning is optimistic about LEGS (Chebyshev) and the runtime FC
// state machine validates them — failures blacklist the portal for
// Z_BLACKLIST_MS and the next goTo() call replans around it.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"
#include "creatures/players/bot/bot_fishcore.hpp"

#include "game/movement/teleport.hpp" // Teleport::getDestPos (live-tile teleport portals)
#include "items/items.hpp"

#include "map/house/house.hpp" // House::getId — route planning refuses other people's houses

#include <algorithm>
#include <array>
#include <chrono>
#include <random> // std::mt19937 / std::random_device — the pre-cap shuffle in buildFishingSpotIndex
#include <unordered_set>

namespace {

// ---- raw cell access: NEVER materializes (no Map::getTile) ----
struct ZCell {
	std::shared_ptr<Tile> tile; // materialized tile (preferred — exact)
	const BasicTile* cached = nullptr; // basic-tile cache entry (owned by the map cache, upstream #4023)
	int32_t x = -1, y = -1, z = -1; // #346: where (the door rule looks the cell up in the startup door tables)
	bool exists() const {
		return tile != nullptr || cached != nullptr;
	}
};

ZCell zCellAt(int32_t x, int32_t y, int32_t z) {
	ZCell c;
	if (x < 0 || y < 0 || x > 0xFFFF || y > 0xFFFF || z < 0 || z >= static_cast<int32_t>(MAP_MAX_LAYERS)) {
		return c;
	}
	MapSector* sector = g_game().map.getMapSector(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
	if (!sector) {
		return c;
	}
	const auto& floor = sector->getFloor(static_cast<uint8_t>(z));
	if (!floor) {
		return c;
	}
	auto tc = botcompat::getTileAndCache(floor, static_cast<uint16_t>(x), static_cast<uint16_t>(y));
	c.tile = std::move(tc.tile);
	c.cached = tc.cachedTile;
	c.x = x;
	c.y = y;
	c.z = z;
	return c;
}

// OR of ItemType floorChange flags for a cached (unmaterialized) tile — this is
// exactly what Tile would carry after internalAddThing set its flags.
// #24: the id a map-placed item settles into once its tile has loaded. On a core that decays map
// items on load (BOT_MAP_ITEMS_DECAY_ON_LOAD, Crystal), an immovable floor-change item with a
// duration follows its decayTo chain until it is no floor change any more (0 = removed). The graph is
// built from CACHED tiles, which are not loaded yet, so without this it kept a HOLE portal on holes
// that are ice or a stone pile by the time a bot arrives. Live tiles keep their live state.
uint16_t zSettledMapId(uint16_t id) {
	if constexpr (!BOT_MAP_ITEMS_DECAY_ON_LOAD) {
		return id;
	}
	for (int i = 0; i < 4 && id != 0; ++i) {
		const ItemType& it = Item::items[id];
		if (it.floorChange == TILESTATE_NONE || it.decayTo < 0 || it.decayTime == 0 || it.movable) {
			break;
		}
		id = static_cast<uint16_t>(it.decayTo);
	}
	return id;
}

uint32_t cachedFcFlags(const BasicTile* bt) {
	uint32_t flags = 0;
	if (bt->ground) {
		flags |= Item::items[zSettledMapId(bt->ground->id)].floorChange;
	}
	for (const auto& it : bt->items) {
		flags |= Item::items[zSettledMapId(it->id)].floorChange;
	}
	return flags;
}

// TILESTATE floorchange flags of a cell (live tile preferred).
uint32_t zFcFlagsAt(int32_t x, int32_t y, int32_t z) {
	ZCell c = zCellAt(x, y, z);
	if (c.tile) {
		uint32_t flags = 0;
		static const TileFlags_t fcBits[] = {
			TILESTATE_FLOORCHANGE_DOWN, TILESTATE_FLOORCHANGE_NORTH, TILESTATE_FLOORCHANGE_SOUTH,
			TILESTATE_FLOORCHANGE_EAST, TILESTATE_FLOORCHANGE_WEST, TILESTATE_FLOORCHANGE_SOUTH_ALT,
			TILESTATE_FLOORCHANGE_EAST_ALT
		};
		for (auto b : fcBits) {
			if (c.tile->hasFlag(b)) {
				flags |= b;
			}
		}
		if constexpr (BOT_MAP_ITEMS_DECAY_ON_LOAD) {
			// #24: a loaded tile whose floor change comes from an item still counting down (spawns load
			// tiles at boot, minutes before the hole closes) is classified as what it settles into.
			if (flags != 0) {
				bool settling = false;
				uint32_t settled = 0;
				auto add = [&](uint16_t id) {
					const uint16_t sid = zSettledMapId(id);
					settling |= sid != id;
					settled |= Item::items[sid].floorChange;
				};
				if (const auto ground = c.tile->getGround()) {
					add(ground->getID());
				}
				if (const auto* items = c.tile->getItemList()) {
					for (const auto& item : *items) {
						add(item->getID());
					}
				}
				if (settling) {
					return settled;
				}
			}
		}
		return flags;
	}
	if (c.cached) {
		return cachedFcFlags(c.cached);
	}
	return 0;
}

// ---- BOT_SUPPLY_REALISM: fishable water ----
//
// The ids `data-otservbr-global/scripts/actions/other/fishing.lua` accepts, restricted to the
// plain sea/shallow set. The specials it also accepts (7236 ice hole, 9582 corpse, 13988
// sandfish, 12560/12561/12563, 21414 Dawnport) are deliberately EXCLUDED: they transform,
// decay, or belong to a quest, and on the plain ids the script's only reward is fish 3578,
// which keeps a bot's catch to a single stackable item type.
//
// Verified against the live map by parsing all 17.8M tiles of otservbr.otbm: 4597-4602 are
// 1.49M tiles, 4609-4614 0.50M, 629-634 19.6k, and every one of the 30 towns has shoreline
// within 50 tiles of its temple.
bool isFishableWaterId(uint16_t id) {
	return (id >= 4597 && id <= 4602)
		|| (id >= 4609 && id <= 4614)
		|| (id >= 629 && id <= 634);
}

// Ground id of a cell without materializing it (live tile preferred, else the BasicTile cache).
uint16_t zGroundIdAt(const ZCell& c) {
	if (c.tile) {
		const auto& g = c.tile->getGround();
		return g ? g->getID() : 0;
	}
	if (c.cached && c.cached->ground) {
		return c.cached->ground->id;
	}
	return 0;
}

// ---- BOT_SUPPLY_REALISM: "clear" water — the ONE predicate for castable water ----
//
// Ground IS the water for every id in isFishableWaterId, so "nothing on top or on the bottom"
// (the fishing feature's own requirement) reduces to one check: the tile's item vector is empty.
// A ship (items.xml fromid="4881" toid="4903") sits ON TOP of ordinary water ground exactly like
// any other item, so this rejects it the same way it would reject a crate or a railing — no
// special-casing of ship ids needed. This is the SINGLE source of truth for both the live scan
// (findNearbyFishingSpot, below) and the prebuilt index's harvest filter (buildZPortalGraph):
// before this fix only the live scan enforced it, so the disk-cached index — built from the raw
// isFishableWaterId(ground) test — kept handing out ship tiles verbatim on every boot. See
// ZCACHE_VERSION's v9 note.
bool zCellIsClearWater(const ZCell& c) {
	if (!c.exists() || !isFishableWaterId(zGroundIdAt(c))) {
		return false;
	}
	if (c.tile) {
		const TileItemVector* items = c.tile->getItemList();
		return !items || items->empty();
	}
	return c.cached && c.cached->items.empty();
}

bool zCellIsClearWaterAt(int32_t x, int32_t y, int32_t z) {
	return zCellIsClearWater(zCellAt(x, y, z));
}

// Actions::canUseFar's own box (actions.cpp:211 — Position::areInRange<7,5>, with checkFloor and
// checkLineOfSight both true by Action's defaults, which fishing.lua never overrides). Matches
// tickFishingRun's own re-validation (bot_supply.cpp) exactly, on purpose: the water tile this
// file hands out and the tile the live cast re-checks before every use must agree on the box, or
// one of them is wrong.
constexpr int32_t FISH_CAST_RANGE_X = 7;
constexpr int32_t FISH_CAST_RANGE_Y = 5;

// Hard ceiling on materializing isSightClear probes across one findNearbyFishingSpot call. Every
// clear-water hit in a stand candidate's throw box costs one Map::getTile-backed sight check
// (checkSightLine, map.cpp) — the only call in this whole feature that actually materializes
// tiles; everything else here reads BasicTile/live-tile without creating either. A shoreline with
// plenty of clear water that is ALSO persistently sight-blocked (a sea wall, say) would otherwise
// let one fishing decision re-probe a full <=15x11 box at every candidate all the way out to
// maxRadius. Same budgeting idiom as Z_DOOR_BRIDGE_BUDGET / PLANNER_LEG_BUDGET.
// (Value lives on BotEngine in bot_engine_impl.hpp — bot_supply.cpp's portal-anchored phase
//  needs the same ceiling, and an anonymous-namespace constant here is invisible to it.)

// Conservative "a creature could stand here" check without materializing.
// Runtime A* is the real authority; this only gates portal landings.
bool zWalkableAt(int32_t x, int32_t y, int32_t z) {
	ZCell c = zCellAt(x, y, z);
	if (c.tile) {
		if (!c.tile->getGround()) {
			return false;
		}
		if (c.tile->hasFlag(TILESTATE_BLOCKSOLID) || c.tile->hasFlag(TILESTATE_FLOORCHANGE) || c.tile->hasFlag(TILESTATE_TELEPORT)) {
			return false;
		}
		return true;
	}
	if (c.cached) {
		if (!c.cached->ground) {
			return false;
		}
		if (Item::items[c.cached->ground->id].blockSolid) {
			return false;
		}
		if (cachedFcFlags(c.cached) != 0) {
			return false;
		}
		for (const auto& it : c.cached->items) {
			const ItemType& t = Item::items[it->id];
			if (t.blockSolid || t.blockPathFind) {
				return false;
			}
			if (it->destX != 0 || it->destY != 0) {
				return false; // teleport tile
			}
		}
		return true;
	}
	return false;
}

// Given water already proven castable from `fallback` (findNearestStand found it in
// `fallback`'s own throw box), search for the walkable tile genuinely CLOSEST to the water itself —
// a bounded ring scan centred on the WATER, radius capped at max(FISH_CAST_RANGE_X,
// FISH_CAST_RANGE_Y): nothing further out than that could ever legally cast here, so this costs
// nothing extra when `fallback` already IS the closest tile, and only a handful of extra
// zWalkableAt/isSightClear probes in the common case where it is not.
//
// This is what makes findNearbyFishingSpot hug the shore instead of settling for whichever stand
// its own outward, bot-centred ring search happened to reach first: that search stops at the FIRST
// ring with ANY castable water, and the water can sit anywhere in a stand's <=7,5 box — including
// the far edge, 7 tiles out, with a walkable tile 1 tile from the water going unconsidered because
// the bot's own position already "worked". Re-centring the search on the water and expanding
// outward from THERE finds that tile instead.
//
// `fallback` is always a safe floor: it is itself a proven legal stand for `water` (that is how the
// caller derived `water` to begin with), so a LOS-budget cut-off or a shore with nothing closer than
// `fallback` returns `fallback` unchanged — never worse than the pre-refinement result, only
// potentially better. Ring order guarantees the first walkable+LOS hit is already the nearest, so
// this returns on first success rather than scanning the whole box.
Position zClosestStandForWater(const Position& water, const Position& fallback, int32_t& losBudget) {
	const int32_t maxR = std::max(FISH_CAST_RANGE_X, FISH_CAST_RANGE_Y);
	for (int32_t r = 1; r <= maxR; ++r) {
		for (int32_t dx = -r; dx <= r; ++dx) {
			if (dx < -FISH_CAST_RANGE_X || dx > FISH_CAST_RANGE_X) {
				continue;
			}
			for (int32_t dy = -r; dy <= r; ++dy) {
				if (std::max(std::abs(dx), std::abs(dy)) != r || dy < -FISH_CAST_RANGE_Y || dy > FISH_CAST_RANGE_Y) {
					continue; // interior of the ring, or outside the rectangular <7,5> throw box
				}
				const int32_t cx = static_cast<int32_t>(water.x) + dx;
				const int32_t cy = static_cast<int32_t>(water.y) + dy;
				if (!zWalkableAt(cx, cy, water.z)) {
					continue;
				}
				if (losBudget <= 0) {
					return fallback; // budget spent — the proven candidate beats an unverified one
				}
				--losBudget;
				const Position cand(static_cast<uint16_t>(cx), static_cast<uint16_t>(cy), water.z);
				if (!g_game().map.isSightClear(cand, water, true)) {
					continue;
				}
				return cand; // nearest-first ring order: the first hit IS the closest
			}
		}
	}
	return fallback; // nothing closer than what the caller already found
}

// Snap a landing to the best walkable tile around (x,y) on floor lz.
// preferSouth = the moveUpstairs() order (ladders/ropes); otherwise the
// stairs/hole order (same column first).
bool zSnapLanding(int32_t x, int32_t y, int32_t lz, bool preferSouth, Position& out) {
	static const int32_t downOrder[][2] = {
		{ 0, 0 }, { 0, 1 }, { 0, -1 }, { -1, 0 }, { 1, 0 }, { 0, -2 }, { -2, 0 }, { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 }
	};
	static const int32_t upOrder[][2] = {
		{ 0, 1 }, { 0, 0 }, { 0, -1 }, { 1, 0 }, { -1, 0 }, { 0, 2 }, { 2, 0 }, { 1, 1 }, { -1, 1 }, { 1, -1 }, { -1, -1 }
	};
	const auto* order = preferSouth ? upOrder : downOrder;
	for (size_t i = 0; i < 11; ++i) {
		const int32_t cx = x + order[i][0];
		const int32_t cy = y + order[i][1];
		if (zWalkableAt(cx, cy, lz)) {
			out = Position(static_cast<uint16_t>(cx), static_cast<uint16_t>(cy), static_cast<uint8_t>(lz));
			return true;
		}
	}
	return false;
}

// House id owning this tile, or 0 for public ground.
//
// Bots must not treat somebody's house or garden as a shortcut: those are private, usually behind
// a door they have no key for, and walking a stranger's bot through them is exactly the kind of
// thing a real player would not do. Route planning therefore refuses house tiles UNLESS the
// destination is inside that same house — a bot delivering itself to a house it owns, or to an NPC
// standing indoors, still works.
uint32_t zHouseIdAt(int32_t x, int32_t y, int32_t z) {
	ZCell c = zCellAt(x, y, z);
	if (c.tile) {
		const auto& house = c.tile->getHouse();
		return house ? house->getId() : 0;
	}
	// Fall back to the static map cache. This used to return 0 for every unmaterialized cell, on
	// the reasoning that such a tile "carries no house data" — but BasicTile::houseId is populated
	// at map load for every cell, materialized or not (mapcache.cpp getOrCreateTileFromCache reads
	// it to decide whether to build a HouseTile at all). The old answer therefore made this guard
	// silently INERT for any house nobody had walked into: routes were free to cut straight through
	// a stranger's living room as long as the map cache had never been materialized there, which
	// for most of the map is the normal state.
	//
	// Consequence of fixing it: a guard that was doing nothing starts doing its job, so a route
	// that used to cross an untouched house is now refused and falls through to the next planner
	// tier. That reaches every goToWithDoors caller (hunts, city routes, dwell roams) via
	// zFindBlockingDoor -> tryBridgeDoorLeg, not just the scoped planner — watch DOOR_BRIDGE
	// give-up counters and route path-fail rates after deploy, not only [ZPLAN].
	if (c.cached) {
		return c.cached->houseId;
	}
	return 0;
}

// BOT_HOUSE_VISIT: classify one house cell for the interior index.
//
// Reads the SAME dual {live tile, BasicTile} pair everything else in this sweep reads, and — this
// is the load-bearing part — classifies furniture through the id table (`Item::items[id]`) rather
// than through TILESTATE flags. A cached tile's flags are not backfilled the way a live tile's
// are, so a TILESTATE_DEPOT test would silently miss every locker in a house nobody has walked
// into, which is most of them. The live depot scans elsewhere in the engine legitimately use the
// flag; a cache-sourced harvest cannot.
//
// `walkable` means "a bot could stand here and idle": real ground, not a floor change or teleport,
// nothing blocking. A tile holding a dummy or a locker is reported as such and NOT as an idle
// candidate — those are destinations to stand NEXT to, not on.
void zClassifyHouseCell(const ZCell& c, bool& outWalkable, bool& outDummy, bool& outLocker) {
	outWalkable = outDummy = outLocker = false;
	if (c.tile) {
		for (const auto* items = c.tile->getItemList(); items != nullptr;) {
			for (const auto& item : *items) {
				const ItemType& t = Item::items[item->getID()];
				if (t.isDummy()) outDummy = true;
				if (t.isDepot()) outLocker = true;
			}
			break;
		}
		outWalkable = c.tile->getGround() != nullptr
			&& !c.tile->hasFlag(TILESTATE_FLOORCHANGE)
			&& !c.tile->hasFlag(TILESTATE_TELEPORT)
			&& !c.tile->hasFlag(TILESTATE_BLOCKSOLID)
			&& !c.tile->hasFlag(TILESTATE_BLOCKPATH);
	} else if (c.cached) {
		if (!c.cached->ground || cachedFcFlags(c.cached) != 0) {
			return;
		}
		bool blocked = Item::items[c.cached->ground->id].blockSolid;
		for (const auto& it : c.cached->items) {
			const ItemType& t = Item::items[it->id];
			if (t.isDummy()) outDummy = true;
			if (t.isDepot()) outLocker = true;
			if (t.blockSolid || t.blockPathFind) blocked = true;
			if (it->destX != 0 || it->destY != 0) return; // teleport tile
		}
		outWalkable = !blocked;
	}
	if (outDummy || outLocker) {
		outWalkable = false; // stand beside these, not on them
	}
}

// Shared 8-neighbour offsets. Both the component build and LocalReach need "this tile itself
// isn't floodable (it's a stair/FC tile you stand NEXT to) — check its neighbours".
constexpr int32_t kNbrOffsets[8][2] = {
	{ 0, 1 }, { 0, -1 }, { 1, 0 }, { -1, 0 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 }
};

// Like zWalkableAt, but a DOOR tile counts as passable regardless of its current open/closed
// state, because goToWithDoors opens doors on demand at walk time. A component build that
// respected the LIVE door state would mark a portal one shut door away as "disconnected" —
// the same class of false verdict this whole fix exists to remove, just inverted.
//
// zWalkableAt itself is deliberately UNCHANGED: it gates portal LANDING validation, where a
// bare door tile really is a bad place to land.
//
// #137: the cell form is what the sweep calls (it already holds the ZCell); the bitmap is built from
// it, so the two cannot drift apart by construction. zFloodPassableFast below reads the bitmap.
// #341: which door made a cell passable, for the per-bot gate of the door BFS. Left NONE when the
// cell is passable without any door escape (open floor, an open door).
struct ZDoorGate {
	BotDoorKind kind = BotDoorKind::NONE;
	uint16_t aid = 0; // the live aid, or (#346) the startup table's when the live one is 0
	uint16_t uid = 0;
	bool fromTable = false; // #346: `aid` came from the startup table (the item had none yet)
	bool questOnLevelItem = false; // a quest aid on a level-door item, reclassified QUEST (isQuestAidOnLevelDoor)
};

// #346 item 4: the door aids a startup script stamps on the map. data-otservbr-global's
// map_attributes_loader.lua (an onStartup globalevent) runs loadLuaMapAction(QuestDoorAction /
// LevelDoorAction) and loadLuaMapUnique(QuestDoorUnique) over startup/tables/door_quest.lua and
// door_level.lua. The zgraph sweep runs later (Game::start, after GAME_STATE_INIT's startup()), so
// the live aids are normally there already; reading the tables too makes the door rule independent
// of that order, and the [DOOR_CENSUS] line proves which case a build saw (tableAid0 = doors the
// table lists that still had aid 0 when the sweep read them: 0 = the script ran first).
// item.lua counts too: its ItemAction rows give 41 quest doors their aid (Falcon 4920, Dream Courts 23101,
// museum 4905 ...), and some of those doors are listed nowhere else.
// EVERY startup table, and the loader that stamps them, is hashed into the zgraph cache header: the sweep
// reads the stamped aids, so any table edit can change which doors are walls. An edit rebuilds the cache.
struct ZDoorTables {
	std::unordered_map<uint64_t, uint16_t> aid; // cell -> aid (door_level.lua), or 0xFFFE = "some storage aid" (door_quest.lua)
	std::unordered_set<uint64_t> itemAid; // cells an ItemAction row stamps (read for quest doors only)
	std::unordered_set<uint64_t> uid; // cells QuestDoorUnique gives a unique id
	uint64_t key = 0; // FNV-1a of every startup table + the loader (0 = the door tables were not found)
	size_t files = 0, questRows = 0, levelRows = 0, uniqueRows = 0, itemRows = 0;
};

uint64_t zDoorCellKey(int32_t x, int32_t y, int32_t z) {
	return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) ^ (static_cast<uint64_t>(static_cast<uint32_t>(y)) << 8)
		^ static_cast<uint64_t>(z & 0xFF);
}

ZDoorTables zLoadDoorTables() {
	ZDoorTables t;
	const std::string startup = g_configManager().getString(DATA_DIRECTORY) + "/startup/";
	const std::string dir = startup + "tables/";
	auto readFile = [](const std::string& path) {
		std::ifstream f(path, std::ios::binary);
		return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	};
	auto read = [&](const char* name) { return readFile(dir + name); };
	uint64_t h = 1469598103934665603ull;
	{
		std::vector<std::string> files { startup + "others/functions.lua" };
		std::error_code ec;
		for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
			if (it->path().extension() == ".lua") {
				files.push_back(it->path().string());
			}
		}
		std::sort(files.begin(), files.end()); // directory order is not stable
		for (const auto& path : files) {
			const std::string text = readFile(path);
			for (const unsigned char ch : path.substr(path.find_last_of("/\\") + 1) + '\0' + text + '\0') {
				h = (h ^ ch) * 1099511628211ull;
			}
			t.files += text.empty() ? 0 : 1;
		}
	}
	static const std::regex pos(R"(x\s*=\s*(\d+)\s*,\s*y\s*=\s*(\d+)\s*,\s*z\s*=\s*(\d+))");
	auto each = [&](const std::string& text, size_t from, size_t to, auto&& fn) {
		for (std::sregex_iterator it(text.begin() + static_cast<std::ptrdiff_t>(from), text.begin() + static_cast<std::ptrdiff_t>(to), pos), end;
		     it != end; ++it) {
			fn(zDoorCellKey(std::stoi((*it)[1]), std::stoi((*it)[2]), std::stoi((*it)[3])));
		}
	};
	const std::string quest = read("door_quest.lua");
	const size_t uniq = std::min(quest.find("QuestDoorUnique"), quest.size());
	each(quest, 0, uniq, [&](uint64_t k) {
		t.aid.emplace(k, 0xFFFE);
		++t.questRows;
	});
	each(quest, uniq, quest.size(), [&](uint64_t k) {
		t.uid.insert(k);
		++t.uniqueRows;
	});
	const std::string item = read("item.lua");
	const size_t itemUniq = std::min(item.find("ItemUnique"), item.size());
	each(item, 0, itemUniq, [&](uint64_t k) {
		t.itemAid.insert(k);
		++t.itemRows;
	});
	each(item, itemUniq, item.size(), [&](uint64_t k) {
		t.uid.insert(k);
		++t.uniqueRows;
	});
	// door_level.lua: `[1030] = { itemId = false, itemPos = { {x..}, ... } }` -- the key is the aid.
	const std::string level = read("door_level.lua");
	static const std::regex key(R"(\[\s*(\d+)\s*\]\s*=)");
	std::vector<std::pair<size_t, uint16_t>> keys;
	for (std::sregex_iterator it(level.begin(), level.end(), key), end; it != end; ++it) {
		keys.emplace_back(static_cast<size_t>(it->position()), static_cast<uint16_t>(std::stoi((*it)[1])));
	}
	for (size_t i = 0; i < keys.size(); ++i) {
		const size_t to = i + 1 < keys.size() ? keys[i + 1].first : level.size();
		each(level, keys[i].first, to, [&](uint64_t k) {
			t.aid[k] = keys[i].second;
			++t.levelRows;
		});
	}
	t.key = (quest.empty() && level.empty()) ? 0 : h;
	return t;
}

// Loaded once per engine instance (a reload is a fresh .so, so it re-reads them).
const ZDoorTables& zDoorTables() {
	static const ZDoorTables t = zLoadDoorTables();
	return t;
}

// The door on this cell, with its effective aid (live, else the startup table's).
void zDoorGateOf(ZDoorGate& g, BotDoorKind kind, uint16_t aid, uint16_t uid, const ZCell& c) {
	g.kind = kind;
	g.aid = aid;
	g.uid = uid;
	g.fromTable = false;
	g.questOnLevelItem = false;
	if (aid == 0 && c.x >= 0) {
		const auto& t = zDoorTables();
		if (auto it = t.aid.find(zDoorCellKey(c.x, c.y, c.z)); it != t.aid.end()) {
			g.aid = it->second;
			g.fromTable = true;
		} else if (kind == BotDoorKind::QUEST && t.itemAid.count(zDoorCellKey(c.x, c.y, c.z))) {
			g.aid = 0xFFFE;
			g.fromTable = true;
		} else if (uid == 0 && t.uid.count(zDoorCellKey(c.x, c.y, c.z))) {
			g.uid = 1; // QuestDoorUnique stamps one at startup
		}
	}
	// A quest script's aid on a level-door item (the Seven Keys doors, aid 23101 on 30033-30036): a quest
	// door, which a bot passes, not a "level 22101" door (ZCACHE v26).
	if (g.kind == BotDoorKind::LEVEL && botnav::isQuestAidOnLevelDoor(g.aid)) {
		g.kind = BotDoorKind::QUEST;
		g.questOnLevelItem = true;
	}
}

// A door no player gets through, so a wall in the map-wide layers: an aid-0 LEVEL door (level_door.lua
// needs aid - 1000, #344) and (#346) an aid-0 QUEST door without a unique id (quest_door.lua needs
// item.actionid > 0 for everybody, bots included; a uid means some other script answers the use).
// The per-bot door BFS gates both anyway; walling them here makes the components agree with it.
bool zDoorSealed(const ZDoorGate& g) {
	return g.aid == 0 && (g.kind == BotDoorKind::LEVEL || (g.kind == BotDoorKind::QUEST && g.uid == 0));
}

// #410: a solid item a bot pushes out of its way (pushMovableBlocker, bot_liveness.cpp): movable, no
// unique id, not IMMOVABLE_ACTION_ID (Item::canBeMoved), and not in a house (a player cannot drag an
// item out of a house it has no rights in; the pusher routes round those). The bot A* already reads
// such a cell as floor (FLAG_IGNOREBLOCKITEM) and the navdump does too; the flood used to read it as a
// wall, so the components split at hunt 1282's statue ((32637,31907,3): `goto` "not reachable within
// door-search bounds", [WP_ORACLE] "another component"). The cached branch mirrors canBeMoved.
bool zCachedItemPushable(const ItemType& t, uint16_t actionId, uint16_t uniqueId) {
	return t.movable && uniqueId == 0 && actionId != IMMOVABLE_ACTION_ID;
}

bool zFloodPassableCellEx(const ZCell& c, ZDoorGate* gate, bool* outMovable) {
	if (outMovable) {
		*outMovable = false;
	}
	if (c.tile) {
		if (!c.tile->getGround() || c.tile->hasFlag(TILESTATE_FLOORCHANGE) || c.tile->hasFlag(TILESTATE_TELEPORT)) {
			return false;
		}
		if (!c.tile->hasFlag(TILESTATE_BLOCKSOLID)) {
			return true;
		}
		bool pushable = false, immovable = Item::items[c.tile->getGround()->getID()].blockSolid;
		if (const auto* items = c.tile->getItemList()) {
			for (const auto& item : *items) {
				const uint16_t id = item->getID();
				if (!BotEngine::getDoorTable().count(id)) {
					if (Item::items[id].blockSolid) {
						(item->canBeMoved() ? pushable : immovable) = true; // #410
					}
					continue;
				}
				// OPENABLE means "in the door table", not merely ItemType::isDoor(). Tibia types a
				// great many solid, permanently-shut things as doors — a stone window (6445) is
				// literally `type="door"` in items.xml — so isDoor() let the flood walk THROUGH
				// WINDOWS. That produced phantom routes: the flood reported a target reachable, the
				// door collector below reported zero doors (it has always keyed on the door table,
				// so it never recognised the window), no DOOR waypoint was ever created, and A*
				// then refused the route because you cannot walk through a window. Measured at
				// Carlin 'Park Lane 3a': flood said reachable, `/cavebot route` said NO PATH over
				// 6 tiles, and the bot either halted 3 tiles short or bounced up and down stairs
				// hunting for a floor route that was never needed.
				//
				// getDoorTable() is already the definition of "openable" used by the door
				// collector and by tryOpenDoorAt, so this makes the flood agree with the two
				// places that act on its answer rather than inventing a third opinion.
				//
				// #341: key-LOCKED doors included. key_door.lua opens them for a bot without a key,
				// so the wall this used to be hid every route through one (1268's 7033). The flood
				// is the view of a bot that passes every gate; the quest-aid and level gates are
				// per bot and are applied by the door BFS from `gate`.
				if (BotEngine::getDoorTable().count(id)) {
					ZDoorGate g;
					zDoorGateOf(g, BotEngine::doorKind(id), item->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID),
						item->getAttribute<uint16_t>(ItemAttribute_t::UNIQUEID), c);
					if (gate) {
						*gate = g;
					}
					// #344 / #346: a sealed door (aid-0 level door, aid-0 quest door with no uid) is a
					// wall in the map-wide layers too; aids the startup tables give count (zDoorGateOf).
					return !zDoorSealed(g);
				}
			}
		}
		// #410: every solid thing here is a pushable item (a movable statue, a crate): passable.
		if (pushable && !immovable && !c.tile->getHouse()) {
			if (outMovable) {
				*outMovable = true;
			}
			return true;
		}
		return false;
	}
	if (c.cached) {
		if (!c.cached->ground || cachedFcFlags(c.cached) != 0) {
			return false;
		}
		bool blocked = Item::items[c.cached->ground->id].blockSolid;
		bool pushable = false; // #410: a solid item the bot would push (see zCachedItemPushable)
		bool openableDoor = false;
		ZDoorGate door;
		for (const auto& it : c.cached->items) {
			const ItemType& t = Item::items[it->id];
			// Same correction as the live branch above: openable means "in the door table". An
			// open door is not blockSolid and so never needs this escape at all; what this branch
			// decides is whether a SOLID door-typed item may be treated as a way through, and for
			// a window the answer is no.
			if (!openableDoor && BotEngine::getDoorTable().count(it->id)) { // #341: locked key doors too
				openableDoor = true;
				zDoorGateOf(door, BotEngine::doorKind(it->id), it->actionId, it->uniqueId, c);
			}
			// blockSolid only, exactly like the live branch's TILESTATE_BLOCKSOLID test. blockPathFind
			// (the protobuf `avoid` flag: chairs, tables, static fields) is a routing preference, not
			// a wall, for the walker this flood stands in for: the bot A* (FLAG_PATHFINDING |
			// FLAG_IGNOREBLOCKITEM, map.cpp getPathfindingTile) ignores it, and the step itself
			// (queryAdd without FLAG_PATHFINDING) never tests TILESTATE_BLOCKPATH at all. Counting it
			// here made the answer depend on whether the tile happened to be materialised: 1,548 of
			// the 1,725 `zpass parity` mismatches were "live passable, cached not" (#225, ZCACHE v15).
			if (t.blockSolid) {
				if (!BotEngine::getDoorTable().count(it->id) && zCachedItemPushable(t, it->actionId, it->uniqueId)) {
					pushable = true; // #410
				} else {
					blocked = true;
				}
			}
			// A teleport TYPE, with or without a stored destination: the live branch's
			// TILESTATE_TELEPORT is set by Item::getTeleport(), i.e. by the type (a magic forcefield
			// whose destination a script sets later, or never, still carries it, and A* refuses it).
			// Testing only destX/destY left those passable in the cached branch (#225 residue).
			if (t.isTeleport() || it->destX != 0 || it->destY != 0) {
				return false; // teleport tile
			}
		}
		if (blocked && openableDoor && gate) {
			*gate = door; // passable only through the door: the BFS gates it per bot
		}
		if (blocked && openableDoor && zDoorSealed(door)) {
			return false; // #344 / #346: a sealed door is a wall for everyone (see the live branch)
		}
		if (!blocked && pushable) {
			if (c.cached->houseId != 0) {
				return false; // #410: no push in a house (see the live branch)
			}
			if (outMovable) {
				*outMovable = true;
			}
			return true;
		}
		return !blocked || openableDoor;
	}
	return false;
}

bool zFloodPassableCell(const ZCell& c) {
	return zFloodPassableCellEx(c, nullptr, nullptr);
}

bool zFloodPassableAt(int32_t x, int32_t y, int32_t z) {
	return zFloodPassableCell(zCellAt(x, y, z));
}

// #137 B: the static passability bitmap (BotEngine::zPass_), published by buildZPortalGraph once it is
// built or loaded, and cleared at the start of every rebuild. TU-local: every reader is in this file.
const botnav::ZPassBitmap* g_zPassActive = nullptr;

// The planner-flood predicate: the bitmap's snapshot of zFloodPassableAt when one exists, else the
// live predicate. Floods and the build-time labelling only -- never A*, a landing or a door check.
inline bool zFloodPassableFast(int32_t x, int32_t y, int32_t z) {
	return g_zPassActive ? g_zPassActive->passable(x, y, z) : zFloodPassableAt(x, y, z);
}

// #137: per-floor component labels over the bitmap's blocks (dense; replaces the per-floor
// unordered_map<cell, label> that made the component pass ~18 s). The floor's blocks are a
// contiguous id range, so the label of a cell is lab[(block - first) * 256 + cell].
struct ZFloorLabels {
	static constexpr uint32_t NONE = UINT32_MAX;
	const botnav::ZPassBitmap* bm = nullptr;
	int32_t z = 0;
	uint32_t first = 0;
	std::vector<uint32_t> lab;
	size_t labelled = 0;

	ZFloorLabels(const botnav::ZPassBitmap& b, int32_t fz) :
		bm(&b), z(fz), first(b.floors[fz].first), lab(static_cast<size_t>(b.floors[fz].count) * 256, NONE) { }
	uint32_t* slot(int32_t x, int32_t y) {
		const int64_t blk = bm->blockOf(x, y, z);
		return blk < 0 ? nullptr : &lab[static_cast<size_t>(blk - first) * 256 + botnav::ZPassBitmap::cellOf(x, y)];
	}
	int32_t get(int32_t x, int32_t y) const {
		const int64_t blk = bm->blockOf(x, y, z);
		if (blk < 0) {
			return -1;
		}
		const uint32_t v = lab[static_cast<size_t>(blk - first) * 256 + botnav::ZPassBitmap::cellOf(x, y)];
		return v == NONE ? -1 : static_cast<int32_t>(v);
	}
	size_t size() const {
		return labelled;
	}
};

// Component id of (x,y) in a floor's dense labels, falling back to a labelled neighbour when (x,y)
// is itself an FC/teleport tile (stairs never get flooded through, so they carry no direct label).
// -1 when nothing is adjacent either.
int32_t zLabelOf(const ZFloorLabels& label, int32_t x, int32_t y) {
	const int32_t direct = label.get(x, y);
	if (direct >= 0) {
		return direct;
	}
	for (const auto& d : kNbrOffsets) {
		const int32_t n = label.get(x + d[0], y + d[1]);
		if (n >= 0) {
			return n;
		}
	}
	return -1;
}

// Bounded local-BFS reachability oracle for the two END legs of a route (start->candidate
// portal, last landing->target). Those positions are arbitrary and were never labelled at build
// time, so they get ONE flood each — computed lazily and reused for every candidate anchored at
// the same origin, never re-run per candidate. Capped by Chebyshev radius AND a hard cell budget
// so a wide-open floor cannot blow the planning tick.
// Cache handle type mirrors BotEngine::zReachCache_ (declared in the impl header); passed in by
// pointer so this anonymous-namespace class can share the engine's map without owning it.
using ZReachCacheMap = std::unordered_map<uint64_t, std::pair<BotEngine::ZReachSet, int64_t>>;

class LocalReach {
public:
	// cache/hits/misses are optional: pass nullptr to force a private flood. Nothing does that
	// any more -- the ad-hoc unlabelled-anchor path used to, on the false premise that its
	// origins were one-off. They are portal positions, which recur across every plan.
	LocalReach(Position origin, int32_t radius, uint32_t budget,
	           ZReachCacheMap* cache = nullptr, uint64_t* hits = nullptr, uint64_t* misses = nullptr,
	           int64_t ttlMs = 0, size_t cacheMax = 0) :
		origin_(origin), radius_(radius), budget_(budget), cache_(cache), hits_(hits),
		misses_(misses), ttlMs_(ttlMs), cacheMax_(cacheMax) { }

	bool reachable(const Position& p) {
		if (p.z != origin_.z || botnav::zCheb(origin_, p) > radius_) {
			return false;
		}
		ensure();
		if (!set_) {
			return false;
		}
		if (set_->count(botTileKey(p))) {
			return true;
		}
		// p may be a stair/FC tile the flood never enters — accept an adjacent reachable tile,
		// the same rule the build-time anchor projection uses.
		for (const auto& d : kNbrOffsets) {
			Position np(static_cast<uint16_t>(static_cast<int32_t>(p.x) + d[0]),
			            static_cast<uint16_t>(static_cast<int32_t>(p.y) + d[1]), p.z);
			if (set_->count(botTileKey(np))) {
				return true;
			}
		}
		return false;
	}

	uint32_t cellsVisited() const {
		return set_ ? static_cast<uint32_t>(set_->size()) : 0;
	}

	bool wasCacheHit() const {
		return cacheHit_;
	}

	// BOT_AMBIENT_ROAM: the flood set itself. Every other consumer only ever asks "is THIS tile
	// reachable", so `set_` stayed private; roam has to ENUMERATE the reachable tiles to pick a
	// random one, which is the one question a membership test cannot answer. Returns nullptr if
	// the flood produced nothing.
	const std::unordered_set<uint64_t>* cells() {
		ensure();
		return set_ ? set_.get() : nullptr;
	}

	uint8_t originZ() const {
		return origin_.z;
	}

private:
	void ensure() {
		if (computed_) {
			return;
		}
		computed_ = true;
		const uint64_t originKey = botTileKey(origin_);
		const int64_t now = OTSYS_TIME();

		if (cache_) {
			auto it = cache_->find(originKey);
			if (it != cache_->end()) {
				if (now < it->second.second) {
					set_ = it->second.first;
					cacheHit_ = true;
					if (hits_) {
						++*hits_;
					}
					return;
				}
				cache_->erase(it); // expired
			}
			if (misses_) {
				++*misses_;
			}
		}

		const auto floodT0 = std::chrono::steady_clock::now();
		auto owned = std::make_shared<std::unordered_set<uint64_t>>();
		if (zFloodPassableFast(origin_.x, origin_.y, origin_.z)) {
			flood(*owned, origin_.x, origin_.y);
		} else {
			// Origin itself unwalkable (mid-transition, or snapped onto a portal tile) — seed from
			// the first passable neighbour instead.
			for (const auto& d : kNbrOffsets) {
				const int32_t nx = static_cast<int32_t>(origin_.x) + d[0];
				const int32_t ny = static_cast<int32_t>(origin_.y) + d[1];
				if (zFloodPassableFast(nx, ny, origin_.z)) {
					flood(*owned, nx, ny);
					break;
				}
			}
		}
		set_ = owned;
		// #135: what a computed flood costs (the leg pricer's share of a plan) and how big it is.
		s_zFloodUsTotal += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now() - floodT0).count());
		s_zFloodCellsTotal += owned->size();
		s_zFloodCountTotal++;

		if (cache_ && cacheMax_ > 0) {
			// Crude size bound: once full, drop the oldest-expiring entry. Floods are all
			// equally valid, so eviction order barely matters — only the memory ceiling does.
			if (cache_->size() >= cacheMax_) {
				auto oldest = cache_->begin();
				for (auto i = cache_->begin(); i != cache_->end(); ++i) {
					if (i->second.second < oldest->second.second) {
						oldest = i;
					}
				}
				cache_->erase(oldest);
				s_zReachEvictions++;
			}
			(*cache_)[originKey] = { set_, now + ttlMs_ };
		}
	}

	// #137: membership during the flood is a window bitset around the origin (every visited cell is
	// within radius_ of it: a cell is only expanded while strictly inside the radius, so its
	// neighbours are at most radius_ away), and the set is filled once per cell. Same visit order,
	// same budget cut-off, same result as the set-probing flood it replaces.
	void flood(std::unordered_set<uint64_t>& visited, int32_t sx, int32_t sy) {
		auto keyOf = [this](int32_t x, int32_t y) {
			return botTileKey(Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y), origin_.z));
		};
		const int32_t ox = static_cast<int32_t>(origin_.x), oy = static_cast<int32_t>(origin_.y);
		const int32_t side = 2 * radius_ + 3; // radius_ + 1 of slack on each side
		// A plain local (~3.3 KB at radius 80), never thread_local: a thread_local with a destructor
		// pins this .so in memory past dlclose, which would keep every inline global alive across
		// `/cavebot reload` -- the "fresh engine every load" invariant.
		std::vector<uint64_t> win((static_cast<size_t>(side) * side + 63) / 64, 0);
		auto mark = [&](int32_t x, int32_t y) -> bool { // false when already marked or outside the window
			const int32_t wx = x - ox + radius_ + 1, wy = y - oy + radius_ + 1;
			if (static_cast<uint32_t>(wx) >= static_cast<uint32_t>(side) || static_cast<uint32_t>(wy) >= static_cast<uint32_t>(side)) {
				return false;
			}
			const size_t bit = static_cast<size_t>(wy) * side + wx;
			uint64_t& w = win[bit >> 6];
			const uint64_t m = uint64_t(1) << (bit & 63);
			if (w & m) {
				return false;
			}
			w |= m;
			return true;
		};
		auto seen = [&](int32_t x, int32_t y) -> bool {
			const int32_t wx = x - ox + radius_ + 1, wy = y - oy + radius_ + 1;
			if (static_cast<uint32_t>(wx) >= static_cast<uint32_t>(side) || static_cast<uint32_t>(wy) >= static_cast<uint32_t>(side)) {
				return true;
			}
			const size_t bit = static_cast<size_t>(wy) * side + wx;
			return (win[bit >> 6] >> (bit & 63)) & 1u;
		};
		std::vector<std::pair<int32_t, int32_t>> queue;
		size_t count = 0;
		visited.reserve(4096);
		if (mark(sx, sy)) {
			visited.insert(keyOf(sx, sy));
			++count;
			queue.push_back({ sx, sy });
		}
		while (!queue.empty() && count < budget_) {
			auto [cx, cy] = queue.back();
			queue.pop_back();
			if (std::max(std::abs(cx - ox), std::abs(cy - oy)) >= radius_) {
				continue; // hit the leg-max boundary
			}
			for (const auto& d : kNbrOffsets) {
				const int32_t nx = cx + d[0], ny = cy + d[1];
				if (count >= budget_ || seen(nx, ny) || !zFloodPassableFast(nx, ny, origin_.z)) {
					continue;
				}
				mark(nx, ny);
				visited.insert(keyOf(nx, ny));
				++count;
				queue.push_back({ nx, ny });
			}
		}
	}

	Position origin_;
	int32_t radius_;
	uint32_t budget_;
	ZReachCacheMap* cache_ = nullptr;
	uint64_t* hits_ = nullptr;
	uint64_t* misses_ = nullptr;
	int64_t ttlMs_ = 0;
	size_t cacheMax_ = 0;
	bool computed_ = false;
	bool cacheHit_ = false;
	BotEngine::ZReachSet set_; // shared with the cache when cached
};

// #139 D-real: the z-planner's flood. Same origin/seed/radius/budget rules and the same shared-cache
// discipline as LocalReach, but the result is a walk-step field (botnav::ZStepField) on the bitmap, so
// a leg is priced in real steps instead of Chebyshev. Membership is identical to LocalReach's at the
// planner's budget (30000 >= the 161x161 disc), which is what keeps every reachability verdict -- and
// therefore every route on open ground -- unchanged.
using ZStepCacheMap = std::unordered_map<uint64_t, std::pair<BotEngine::ZStepPtr, int64_t>>;

class StepReach {
public:
	StepReach(Position origin, int32_t radius, uint32_t budget, ZStepCacheMap* cache, uint64_t* hits, uint64_t* misses,
	          int64_t ttlMs, size_t cacheMax) :
		origin_(origin), radius_(radius), budget_(budget), cache_(cache), hits_(hits), misses_(misses), ttlMs_(ttlMs),
		cacheMax_(cacheMax) { }

	// Walk steps to p (p itself or, for a stair you stand beside, a neighbour + 1), or -1.
	int32_t steps(const Position& p) {
		if (p.z != origin_.z || botnav::zCheb(origin_, p) > radius_) {
			return -1;
		}
		ensure();
		return field_ ? field_->stepsTo(p) : -1;
	}
	bool reachable(const Position& p) {
		return steps(p) >= 0;
	}
	uint32_t cellsVisited() const {
		return field_ ? field_->cells : 0;
	}
	const BotEngine::ZStepPtr& field() {
		ensure();
		return field_;
	}

private:
	void ensure() {
		if (computed_) {
			return;
		}
		computed_ = true;
		const uint64_t originKey = botTileKey(origin_);
		const int64_t now = OTSYS_TIME();
		if (cache_) {
			auto it = cache_->find(originKey);
			if (it != cache_->end()) {
				if (now < it->second.second) {
					field_ = it->second.first;
					if (hits_) {
						++*hits_;
					}
					return;
				}
				cache_->erase(it);
			}
			if (misses_) {
				++*misses_;
			}
		}
		const auto floodT0 = std::chrono::steady_clock::now();
		auto owned = std::make_shared<botnav::ZStepField>();
		const uint8_t z = origin_.z;
		auto pass = [z](int32_t x, int32_t y) { return zFloodPassableFast(x, y, z); };
		if (pass(origin_.x, origin_.y)) {
			owned->build(pass, origin_.x, origin_.y, z, radius_, origin_.x, origin_.y, 0, budget_);
		} else {
			for (const auto& d : kNbrOffsets) {
				const int32_t nx = static_cast<int32_t>(origin_.x) + d[0], ny = static_cast<int32_t>(origin_.y) + d[1];
				if (pass(nx, ny)) {
					owned->build(pass, origin_.x, origin_.y, z, radius_, nx, ny, 1, budget_);
					break;
				}
			}
		}
		field_ = owned;
		s_zFloodUsTotal += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now() - floodT0).count());
		s_zFloodCellsTotal += owned->cells;
		s_zFloodCountTotal++;
		if (cache_ && cacheMax_ > 0) {
			if (cache_->size() >= cacheMax_) {
				auto oldest = cache_->begin();
				for (auto i = cache_->begin(); i != cache_->end(); ++i) {
					if (i->second.second < oldest->second.second) {
						oldest = i;
					}
				}
				cache_->erase(oldest);
				s_zReachEvictions++;
			}
			(*cache_)[originKey] = { field_, now + ttlMs_ };
		}
	}

	Position origin_;
	int32_t radius_;
	uint32_t budget_;
	ZStepCacheMap* cache_ = nullptr;
	uint64_t* hits_ = nullptr;
	uint64_t* misses_ = nullptr;
	int64_t ttlMs_ = 0;
	size_t cacheMax_ = 0;
	bool computed_ = false;
	BotEngine::ZStepPtr field_;
};

// ============================================================================
// BOT_ROUTE_SPLICE — the walkability probe behind city-route detour splicing.
//
// An authored city route often walks INTO the temple and straight back out, because
// `farmine|carpet~depot` is literally `carpet~temple` + `temple~depot` concatenated. The splice
// pass elides such a z-excursion and jumps the bot from the waypoint before it to the waypoint
// after it. That jump is unwaypointed, so before blessing one we must prove the bot can actually
// walk it. These are the three gates that prove it.
//
// EVERYTHING HERE IS PLAYER-FREE, and that is a hard requirement, not a convenience.
// loadCityRouteCore runs for HIBERNATED bots, which have no Player at all. A probe needing one
// would splice for awake bots and not for hibernated ones — the live/virtual divergence that made
// a24c5b909 largely inert in production. It also rules out the real A* kernel: Map::canWalkTo
// returns nullptr for a null creature (map.cpp:658-661), so botnav::findPath with no creature
// reports every tile unwalkable and would silently decline every splice.
//
// All three gates are conservative by construction: a failure DECLINES the splice and the bot
// walks today's authored route unchanged. The only error this probe can make cheaply is refusing
// a gap that was in fact fine.
// ============================================================================

// Strict cousin of zFloodPassableAt. It is deliberately NOT that function, and the difference is
// the whole point:
//
//   DOORS. zFloodPassableAt treats an openable door tile as passable, on the stated premise that
//   "goToWithDoors opens doors on demand at walk time" (see its comment above). That premise is
//   false for THIS consumer. A spliced gap is walked by followWaypoints' plain-goTo branch, and
//   the door fallback there is excluded for NODE waypoints outright:
//       if (waypoint.type != WaypointType::NODE) { if (tryOpenDoors(...)) ... }   [bot_waypoint.cpp]
//   So nothing would ever open a door on a spliced gap. A splice across a door would A*-fail into
//   it for perWpStuckMs (30 s) and then skip the waypoint — for every bot, on every trip, forever,
//   because the splice is cached. Hence: any door-table item at all disqualifies the tile,
//   INCLUDING an open one, since an open door can be shut later and no waypoint exists to reopen it.
//
//   HOUSES. The "never route through somebody's home" rule lives in the planner tiers
//   (zFindDoorsOnPathImpl's houseGuard), not in the flood. Without this check a corner-cut through
//   a stranger's living room would be blessed here.
//
// It inherits zFloodPassableAt's rejection of FC and teleport tiles, which is what makes an anchor
// sitting on a stair tile decline automatically rather than producing a gap A* can never complete.
bool botSpliceWalkableAt(int32_t x, int32_t y, int32_t z) {
	if (!zFloodPassableAt(x, y, z)) {
		return false; // not walkable even under the permissive rules
	}
	if (zHouseIdAt(x, y, z) != 0) {
		return false; // somebody's house
	}
	// zFloodPassableAt may have accepted this tile *because* of its door escape. Re-inspect and
	// reject anything carrying a door-table item, open or shut.
	const ZCell c = zCellAt(x, y, z);
	if (c.tile) {
		if (const auto* items = c.tile->getItemList()) {
			for (const auto& item : *items) {
				if (BotEngine::getDoorTable().count(item->getID())) {
					return false;
				}
			}
		}
		return true;
	}
	if (c.cached) {
		for (const auto& it : c.cached->items) {
			if (BotEngine::getDoorTable().count(it->id)) {
				return false;
			}
		}
		return true;
	}
	return false;
}

// Gate 6b. Same-floor 8-connected BFS from `from` to `to` over botSpliceWalkableAt, returning the
// STEP COUNT, or -1 if unreachable.
//
// Step count, not mere reachability: gate 6c compares the walk against its own straight line, and
// a membership test (which is all LocalReach offers) cannot answer that. A tile 6 away that needs
// a 40-step walk around a wall is reachable and is still a bad splice.
//
// The Chebyshev radius bound is load-bearing, not just a budget: a path that leaves the box and
// comes back is deliberately NOT found. If the bot would have to walk well outside the corridor
// the authored route establishes, we do not want that splice at all.
//
// Note the deliberate DIVERGENCE from LocalReach::reachable, which accepts a target via an
// 8-neighbour fallback when the target tile itself is one the flood will not enter. We do the
// opposite and require BOTH endpoints to be strictly walkable. LocalReach is asking "is this
// region connected", where projecting onto a neighbour is the right answer for a stair tile; we
// are asking "will the walker arrive ON this exact tile", and for a FC tile the answer is no,
// because A* refuses to path onto one.
int32_t botSpliceStepDist(const Position& from, const Position& to, int32_t radius, uint32_t budget) {
	if (from.z != to.z) {
		return -1;
	}
	if (botnav::zCheb(from, to) > radius) {
		return -1;
	}
	if (from.x == to.x && from.y == to.y) {
		return 0;
	}
	// Both endpoints must themselves be walkable under the strict predicate. Without this an
	// anchor sitting on a FLOORCHANGE tile (typed `stand` in imported data, invisible to any
	// offline check) would yield a gap the live A* can never complete, since A* refuses FC tiles.
	if (!botSpliceWalkableAt(from.x, from.y, from.z) || !botSpliceWalkableAt(to.x, to.y, to.z)) {
		return -1;
	}

	const uint64_t goal = botTileKey(to);
	std::unordered_set<uint64_t> visited;
	std::vector<std::pair<Position, int32_t>> queue; // tile + steps from `from`
	size_t head = 0;
	visited.insert(botTileKey(from));
	queue.emplace_back(from, 0);

	while (head < queue.size()) {
		const auto [cur, steps] = queue[head++];
		for (const auto& d : kNbrOffsets) {
			const int32_t nx = static_cast<int32_t>(cur.x) + d[0];
			const int32_t ny = static_cast<int32_t>(cur.y) + d[1];
			const Position np(static_cast<uint16_t>(nx), static_cast<uint16_t>(ny), from.z);
			if (botnav::zCheb(from, np) > radius) {
				continue; // outside the corridor we are willing to bless
			}
			const uint64_t nk = botTileKey(np);
			if (visited.count(nk)) {
				continue;
			}
			if (nk == goal) {
				return steps + 1;
			}
			if (visited.size() >= budget) {
				return -1; // budget exhausted before reaching the goal
			}
			if (!botSpliceWalkableAt(nx, ny, from.z)) {
				continue;
			}
			visited.insert(nk);
			queue.emplace_back(np, steps + 1);
		}
	}
	return -1;
}

// Find the CLOSED, OPENABLE door that stands between the bot and `target`.
//
// Why a BFS and not "nearest door by distance": a cluster of six doors sits around the Thais
// castle approach, and picking the raw nearest flips between doors on opposite sides of the bot as
// it shuffles — a ping-pong. Expanding outward from the bot through door-PERMISSIVE terrain visits
// tiles in true walking order, so the first door found is genuinely the first one in the way.
//
// The progress filter matters as much: a door is only a candidate if standing at it gets the bot
// CLOSER to the target than it is now. Without it the BFS happily returns a door behind the bot.
//
// Deliberately reuses zFloodPassableAt, the same predicate the portal-graph components are built
// from, so "the planner thought this was connected" and "the bot can bridge to it" agree by
// construction. Bounded by radius and cell budget like every other flood here.
// Every closed-but-openable door that lies ON the actual route from `from` to `target`,
// in walking order.
//
// The previous version returned any openable door found in a 24-tile flood that happened to be
// closer to the target than the start. That is not "in the way" — it is "vaguely over there", so
// the bot detoured to doors off to the side of its route and tried to open them. Worse, the caller
// then re-ran the search FROM that door, wandering further off course each time.
//
// This reconstructs the real path instead: BFS over door-permissive terrain with parent links,
// then walk the chain back from the target and keep only the door tiles the path actually crosses.
// A door the route never touches is never returned, so the bot only opens what genuinely blocks it.
//
// `houseGuard` rejects tiles belonging to a house other than the ones this route legitimately
// touches, so a route is never planned through somebody's home or garden — see zHouseIdAt.
//
// TWO houses are admitted, not one. The destination's house is the obvious case: a bot walking to
// an NPC indoors, or to a house it is visiting, must be allowed inside. The house the bot is
// STANDING IN is the non-obvious one, and omitting it is fatal the moment a bot can be indoors at
// all: leaving a house for a public destination gives allowedHouse == 0, every neighbour of the
// bot's own tile is house ground with hid != 0, and the flood dies on its first step — unable to
// reach the very door it needs to open. That went unnoticed for as long as it did because nothing
// could put a bot inside a house in the first place (HouseTile::queryAdd refuses an uninvited
// player), so this guard had only ever been exercised walking IN.
//
// #341: `botLevel` is the one per-bot input. The flood predicate is the every-gate-passed view, so a
// door that only some bots get through is gated HERE, where the live door item and the bot are both
// known: an aid-0 quest or level door (its script refuses everybody) and a level door above the
// bot's level are walls to this BFS (BotEngine::doorAdmitsBot). The cell is only inspected when the
// flood let it through on a door escape, i.e. for closed doors, so open floor costs nothing extra.
uint64_t s_doorGateRefused = 0; // #341 telemetry: door cells the BFS refused for the bot's level / aid
int64_t s_doorGateLastLogMs = 0;

// #410: pushable-item cells in the door BFS. The BFS is unweighted, so the push is weighted
// lexicographically: pass 1 treats a pushable cell as a wall (the route a player would take without
// moving anything wins whenever one exists inside the bounds); only when pass 1 fails (empty frontier
// or budget) after touching such a cell does pass 2 run with them admitted. A cell the pusher already
// gave up on (s_moveBlockerAvoid) stays a wall in both. Logged as `[MOVE_BLOCKER] flood` (5-min).
struct ZFloodMovableStats {
	uint32_t pass2 = 0, pass2Reached = 0, avoided = 0;
	int64_t windowStartMs = 0;
};
ZFloodMovableStats s_zFloodMovable;

void zFloodMovableNote(bool reached) {
	auto& st = s_zFloodMovable;
	const int64_t now = OTSYS_TIME();
	if (st.windowStartMs == 0) {
		st.windowStartMs = now;
	}
	st.pass2++;
	if (reached) {
		st.pass2Reached++;
	}
	if (now - st.windowStartMs >= 300000) {
		botlog::debug("[MOVE_BLOCKER] flood 5m pass2={} reached={} avoidedCells={}", st.pass2, st.pass2Reached, st.avoided);
		st = ZFloodMovableStats {};
		st.windowStartMs = now;
	}
}

bool zFindDoorsOnPathPass(const Position& from, const Position& target, int32_t radius,
                          uint32_t budget, uint32_t allowedHouseId, uint32_t fromHouseId, uint32_t botLevel,
                          std::vector<Position>& outDoors, bool* outBudgetExhausted, bool* outGateRefused,
                          bool admitMovable, bool* outSawMovable) {
	outDoors.clear();
	if (outBudgetExhausted) *outBudgetExhausted = false;
	if (outGateRefused) *outGateRefused = false;
	if (from.z != target.z) {
		return false;
	}
	std::unordered_map<uint64_t, uint64_t> parent; // tile key -> predecessor key
	std::unordered_map<uint64_t, Position> posOf;
	std::vector<Position> queue;
	const uint64_t fromKey = botTileKey(from);
	parent[fromKey] = fromKey;
	posOf[fromKey] = from;
	queue.push_back(from);

	const uint64_t targetKey = botTileKey(target);
	bool reached = false;
	size_t head = 0;
	while (head < queue.size() && parent.size() < budget) {
		const Position cur = queue[head++];
		if (botTileKey(cur) == targetKey) {
			reached = true;
			break;
		}
		for (const auto& d : kNbrOffsets) {
			const int32_t nx = static_cast<int32_t>(cur.x) + d[0];
			const int32_t ny = static_cast<int32_t>(cur.y) + d[1];
			const Position np(static_cast<uint16_t>(nx), static_cast<uint16_t>(ny), from.z);
			const uint64_t nk = botTileKey(np);
			if (parent.count(nk)) {
				continue;
			}
			if (std::max(std::abs(nx - static_cast<int32_t>(from.x)),
			             std::abs(ny - static_cast<int32_t>(from.y))) > radius) {
				continue;
			}
			// The target itself is admitted even when it is an FC/portal tile: that is the tile
			// we are trying to REACH, and portals are never flood-passable by construction.
			const bool isTarget = (nk == targetKey);
			if (!isTarget) {
				ZDoorGate gate;
				bool movableCell = false;
				if (!zFloodPassableCellEx(zCellAt(nx, ny, from.z), &gate, &movableCell)) {
					continue;
				}
				if (movableCell) { // #410
					if (outSawMovable) *outSawMovable = true;
					if (!admitMovable) {
						continue;
					}
					if (moveBlockerAvoidAt(np) != nullptr) {
						s_zFloodMovable.avoided++;
						continue;
					}
				}
				// #344: botLevel == BOT_DOOR_GATE_OFF = the static view (every door admitted), used to
				// tell "walled by a door gate" from "walled".
				if (gate.kind != BotDoorKind::NONE && botLevel != BOT_DOOR_GATE_OFF
				    && !BotEngine::doorAdmitsBot(gate.kind, gate.aid, botLevel)) {
					if (outGateRefused) *outGateRefused = true;
					++s_doorGateRefused;
					const int64_t now = OTSYS_TIME();
					if (now - s_doorGateLastLogMs >= 30000) {
						s_doorGateLastLogMs = now;
						botlog::debug("[DOOR_GATE] refused {} door at ({},{},{}) aid={} for level {} (leg ({},{},{})->({},{},{})) total={}",
							BotEngine::doorKindName(gate.kind), nx, ny, from.z, gate.aid, botLevel, from.x, from.y, from.z,
							target.x, target.y, target.z, s_doorGateRefused);
					}
					continue;
				}
				const uint32_t hid = zHouseIdAt(nx, ny, from.z);
				if (hid != 0 && hid != allowedHouseId && hid != fromHouseId) {
					continue; // someone else's house — not a shortcut
				}
			}
			parent[nk] = botTileKey(cur);
			posOf[nk] = np;
			queue.push_back(np);
		}
	}
	if (!reached) {
		// The loop stops on an empty frontier (truly unreachable within `radius`) OR on the node
		// budget with tiles still queued: the latter is "unknown", not "unreachable" (#54).
		if (outBudgetExhausted) *outBudgetExhausted = head < queue.size();
		return false;
	}
	// Walk back from the target collecting doors, then reverse into walking order.
	uint64_t k = targetKey;
	while (true) {
		const uint64_t pk = parent[k];
		const Position p = posOf[k];
		if (k != targetKey && k != fromKey) {
			// A closed openable door: not plain-walkable (A* refuses it) but flood-passable.
			if (!zWalkableAt(p.x, p.y, p.z) && zFloodPassableAt(p.x, p.y, p.z)) {
				const auto& tile = g_game().map.getTile(p);
				if (tile) {
					if (const auto* items = tile->getItemList()) {
						for (const auto& item : *items) {
							const uint16_t id = item->getID();
							if (BotEngine::getDoorTable().count(id)) { // #341: locked key doors too
								outDoors.push_back(p);
								break;
							}
						}
					}
				}
			}
		}
		if (pk == k) {
			break;
		}
		k = pk;
	}
	std::reverse(outDoors.begin(), outDoors.end());
	return true;
}

bool zFindDoorsOnPathImpl(const Position& from, const Position& target, int32_t radius,
                          uint32_t budget, uint32_t allowedHouseId, uint32_t fromHouseId, uint32_t botLevel,
                          std::vector<Position>& outDoors, bool* outBudgetExhausted = nullptr, bool* outGateRefused = nullptr) {
	bool sawMovable = false, exhausted = false;
	if (zFindDoorsOnPathPass(from, target, radius, budget, allowedHouseId, fromHouseId, botLevel, outDoors, &exhausted,
	        outGateRefused, false, &sawMovable)) {
		if (outBudgetExhausted) *outBudgetExhausted = false;
		return true;
	}
	if (!sawMovable) {
		// Unreachable (or "unknown": budget) without ever touching a pushable cell: pass 2 is the same search.
		if (outBudgetExhausted) *outBudgetExhausted = exhausted;
		return false;
	}
	// Pass 1 touched a pushable cell: pass 2 also runs after a budget stop, since the walled cell may be
	// the short way (rare: only a flood that met such a cell pays twice, each bounded by `budget`).
	const bool reached = zFindDoorsOnPathPass(from, target, radius, budget, allowedHouseId, fromHouseId, botLevel, outDoors,
		outBudgetExhausted, outGateRefused, true, nullptr);
	zFloodMovableNote(reached);
	return reached;
}

// Replica of Tile::queryDestination (tile.cpp:932) for the DOWN direction —
// including the offset-tile SOUTH_ALT/EAST_ALT checks the dead
// computeFloorChangeDest missed. Falls back to snapping when the computed
// tile is not walkable.
bool zStairsDownLanding(int32_t x, int32_t y, int32_t z, Position& out) {
	const int32_t dz = z + 1;
	// queryDestination checks (x, y-1, dz) for SOUTH_ALT and (x-1, y, dz) for EAST_ALT first.
	if (zFcFlagsAt(x, y - 1, dz) & TILESTATE_FLOORCHANGE_SOUTH_ALT) {
		if (zWalkableAt(x, y - 2, dz)) {
			out = Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y - 2), static_cast<uint8_t>(dz));
			return true;
		}
	} else if (zFcFlagsAt(x - 1, y, dz) & TILESTATE_FLOORCHANGE_EAST_ALT) {
		if (zWalkableAt(x - 2, y, dz)) {
			out = Position(static_cast<uint16_t>(x - 2), static_cast<uint16_t>(y), static_cast<uint8_t>(dz));
			return true;
		}
	} else {
		int32_t dx = x, dy = y;
		const uint32_t below = zFcFlagsAt(x, y, dz);
		if (below & TILESTATE_FLOORCHANGE_NORTH) {
			++dy;
		}
		if (below & TILESTATE_FLOORCHANGE_SOUTH) {
			--dy;
		}
		if (below & TILESTATE_FLOORCHANGE_SOUTH_ALT) {
			dy -= 2;
		}
		if (below & TILESTATE_FLOORCHANGE_EAST) {
			--dx;
		}
		if (below & TILESTATE_FLOORCHANGE_EAST_ALT) {
			dx -= 2;
		}
		if (below & TILESTATE_FLOORCHANGE_WEST) {
			++dx;
		}
		if (zWalkableAt(dx, dy, dz)) {
			out = Position(static_cast<uint16_t>(dx), static_cast<uint16_t>(dy), static_cast<uint8_t>(dz));
			return true;
		}
	}
	return zSnapLanding(x, y, dz, false, out);
}

// Replica of the UP branch of queryDestination (own-tile flags decide the offset).
bool zStairsUpLanding(int32_t x, int32_t y, int32_t z, uint32_t ownFlags, Position& out) {
	const int32_t dz = z - 1;
	int32_t dx = x, dy = y;
	if (ownFlags & TILESTATE_FLOORCHANGE_NORTH) {
		--dy;
	}
	if (ownFlags & TILESTATE_FLOORCHANGE_SOUTH) {
		++dy;
	}
	if (ownFlags & TILESTATE_FLOORCHANGE_EAST) {
		++dx;
	}
	if (ownFlags & TILESTATE_FLOORCHANGE_WEST) {
		--dx;
	}
	if (ownFlags & TILESTATE_FLOORCHANGE_SOUTH_ALT) {
		dy += 2;
	}
	if (ownFlags & TILESTATE_FLOORCHANGE_EAST_ALT) {
		dx += 2;
	}
	if (zWalkableAt(dx, dy, dz)) {
		out = Position(static_cast<uint16_t>(dx), static_cast<uint16_t>(dy), static_cast<uint8_t>(dz));
		return true;
	}
	return zSnapLanding(x, y, dz, false, out);
}

// #298: the one shovel pile onUseShovel opens when it is a stacked item (data-otservbr-global
// register_actions.lua: `target.itemid == 867` -> 868). The other SHOVEL_HOLE_IDS only work as ground.
constexpr uint16_t SHOVEL_PILE_STACKED_ID = 867;

bool idInVector(const std::vector<uint16_t>& v, uint16_t id) {
	return std::find(v.begin(), v.end(), id) != v.end();
}

// Classify one column cell into 0..n directed portals. Shared by the graph
// build and the dumpnav-v2 region collector.
void zClassifyCell(int32_t x, int32_t y, int32_t z, const ZCell& c, std::vector<botnav::ZPortal>& out) {
	uint32_t fcFlags = 0;
	bool ladder = false, sewer = false, shovel = false, rope = false;
	// #298: a stone pile STACKED on the floor (867 on sand or jungle floor; 1381, 1382, 265, 273, 277,
	// 281, 353, 394, 1222, 1231, 1246, 1250, 1464). onUseShovel turns it into the walk-on hole 868
	// (floorchange down). Unlike a ground pile it does not move the player, so the drop is the hole's:
	// stepping in lands where Tile::queryDestination puts it (zStairsDownLanding), not a forced landing.
	bool shovelStacked = false;
	// #443: the stone pile 1822 on a scripted-pile tile (botnav::kShovelScriptedPiles): onUseShovel
	// teleports the user to the script's own destination. 1822 anywhere else is decoration.
	const botnav::ShovelScriptedPile* scriptedPile = botnav::shovelScriptedPileAt(x, y, z);
	bool shovelScripted = false;
	Position teleportDest {};
	bool teleport = false;

	if (c.tile) {
		fcFlags = zFcFlagsAt(x, y, z); // live flags
		if (auto ground = c.tile->getGround()) {
			const uint16_t gid = zSettledMapId(ground->getID()); // #24
			ladder |= ground->isLadder() || isLadderItemId(gid);
			sewer |= gid == SEWER_ITEM_ID;
			shovel |= idInVector(SHOVEL_HOLE_IDS, gid);
			shovelScripted |= scriptedPile && gid == botnav::SHOVEL_SCRIPTED_PILE_ID;
			rope |= idInVector(ROPE_SPOT_IDS, gid);
		}
		if (const auto* items = c.tile->getItemList()) {
			for (const auto& item : *items) {
				const uint16_t id = zSettledMapId(item->getID()); // #24
				ladder |= Item::items[id].isLadder() || isLadderItemId(id);
				sewer |= id == SEWER_ITEM_ID;
				rope |= id == 12935;
				shovelStacked |= id == SHOVEL_PILE_STACKED_ID;
				shovelScripted |= scriptedPile && id == botnav::SHOVEL_SCRIPTED_PILE_ID;
			}
		}
		if (const auto& tp = c.tile->getTeleportItem()) {
			teleportDest = tp->getDestPos();
			teleport = teleportDest.x != 0 || teleportDest.y != 0;
		}
	} else if (c.cached) {
		fcFlags = cachedFcFlags(c.cached);
		auto classifyId = [&](uint16_t id) {
			const ItemType& it = Item::items[id];
			ladder |= it.isLadder() || isLadderItemId(id);
			sewer |= id == SEWER_ITEM_ID;
			rope |= id == 12935;
		};
		if (c.cached->ground) {
			const uint16_t gid = zSettledMapId(c.cached->ground->id); // #24
			classifyId(gid);
			shovel |= idInVector(SHOVEL_HOLE_IDS, gid);
			shovelScripted |= scriptedPile && gid == botnav::SHOVEL_SCRIPTED_PILE_ID;
			rope |= idInVector(ROPE_SPOT_IDS, gid);
		}
		for (const auto& bi : c.cached->items) {
			const uint16_t iid = zSettledMapId(bi->id); // #24
			classifyId(iid);
			shovelStacked |= iid == SHOVEL_PILE_STACKED_ID;
			shovelScripted |= scriptedPile && iid == botnav::SHOVEL_SCRIPTED_PILE_ID;
			if (bi->destX != 0 || bi->destY != 0) {
				teleportDest = Position(bi->destX, bi->destY, bi->destZ);
				teleport = true;
			}
		}
	} else {
		return;
	}

	const Position pos(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
	Position land;

	// A portal can only go up if there IS a floor above, and down if there is one below.
	// Without these, z==0 computes a landing at z-1 == -1, which `static_cast<uint8_t>`
	// wraps to 255 — and every consumer then indexes a MAP_MAX_LAYERS-sized array with it.
	// That is a real 239-byte stack smash in buildZPortalGraph (found by ASan); it corrupted
	// a neighbouring local and surfaced later as a SIGSEGV in unrelated code.
	const bool canGoUp = z > 0;
	const bool canGoDown = z + 1 < MAP_MAX_LAYERS;

	if (teleport) {
		if (zWalkableAt(teleportDest.x, teleportDest.y, teleportDest.z) || zSnapLanding(teleportDest.x, teleportDest.y, teleportDest.z, false, teleportDest)) {
			out.push_back({ pos, teleportDest, botnav::ZPortalKind::TELEPORT, teleportDest.z > z });
		}
		return; // a teleport tile is nothing else
	}

	if (fcFlags & TILESTATE_FLOORCHANGE_DOWN) {
		if (canGoDown && zStairsDownLanding(x, y, z, land)) {
			out.push_back({ pos, land, botnav::ZPortalKind::HOLE, true });
		}
	} else if (fcFlags != 0) {
		// UP-flag transition (stairs/ramps with N/S/E/W or *_ALT flags)
		if (canGoUp && zStairsUpLanding(x, y, z, fcFlags, land)) {
			out.push_back({ pos, land, botnav::ZPortalKind::STAIRS, false });
		}
	}

	// USE-item mechanisms (these carry no FLOORCHANGE tile flags — the exact
	// gap that makes them invisible to A* and to navdump v1).
	//
	// zSnapLandingT replaces the old zSnapLanding for these four kinds. The old one tried
	// candidates the real mechanics never try (the self tile, radius-2 neighbours) and REJECTED
	// the portal when nothing was walkable — where the actual scripts force-place the player.
	// That silently dropped or mis-landed ladder/rope/sewer/shovel portals. It always succeeds
	// now, and reports whether the landing was forced so the planner can check that exact tile
	// instead of trusting a neighbour's reachability.
	auto walkable = [](int32_t wx, int32_t wy, int32_t wz) {
		return zWalkableAt(wx, wy, wz);
	};
	bool forced = false;
	if (ladder && canGoUp) {
		botnav::zSnapLandingT(x, y, z - 1, botnav::ZSnapMode::UP_SCAN, walkable, land, forced);
		out.push_back({ pos, land, botnav::ZPortalKind::LADDER, false, forced });
	}
	if (rope && canGoUp) {
		botnav::zSnapLandingT(x, y, z - 1, botnav::ZSnapMode::UP_SCAN, walkable, land, forced);
		out.push_back({ pos, land, botnav::ZPortalKind::ROPE_SPOT, false, forced });
	}
	if (sewer && canGoDown && !(fcFlags & TILESTATE_FLOORCHANGE_DOWN)) {
		botnav::zSnapLandingT(x, y, z + 1, botnav::ZSnapMode::DOWN_FORCED, walkable, land, forced);
		out.push_back({ pos, land, botnav::ZPortalKind::SEWER, true, forced });
	}
	if (shovel && canGoDown && !(fcFlags & TILESTATE_FLOORCHANGE_DOWN)) {
		botnav::zSnapLandingT(x, y, z + 1, botnav::ZSnapMode::DOWN_FORCED, walkable, land, forced);
		out.push_back({ pos, land, botnav::ZPortalKind::SHOVEL_HOLE, true, forced });
	} else if (shovelStacked && canGoDown && !(fcFlags & TILESTATE_FLOORCHANGE_DOWN)) {
		// #298: dig, then step into the opened hole. No landing below means no portal, as for a hole.
		if (zStairsDownLanding(x, y, z, land)) {
			out.push_back({ pos, land, botnav::ZPortalKind::SHOVEL_HOLE, true, false });
		}
	}
	if (shovelScripted) {
		// #443: the script's player:teleportTo(dest) -- exact tile, no snap, so forced (the planner checks
		// that tile itself, never a neighbour's reachability).
		land = Position(static_cast<uint16_t>(scriptedPile->lx), static_cast<uint16_t>(scriptedPile->ly),
		                static_cast<uint8_t>(scriptedPile->lz));
		out.push_back({ pos, land, botnav::ZPortalKind::SHOVEL_HOLE, scriptedPile->lz > z, true });
	}
}

} // namespace

// #275 in-view guard: the staging tile for a staged walk-in. BFS out of where the bot is (same
// floor, botSpliceWalkableAt: no FC/teleport tiles, no houses, no door tiles), so the first hit is
// the off-screen tile with the SHORTEST walk back -- reachable by construction, which is the
// property chooseAssemblyStagingPos needed up to 24 A* checks to establish. Also free and
// placement-safe (isUnsafeWakeTile, occupancy, this burst's reservations).
Position BotEngine::findInViewStagingTile(BotState& bot, const Position& from, int32_t radius, uint32_t budget, int margin) {
	PlaceTally guard(this, PlacePath::INVIEW); // #32
	const uint8_t guardRules = wakePlaceRules(bot);
	std::unordered_set<uint64_t> visited;
	std::vector<Position> queue;
	size_t head = 0;
	visited.insert(botTileKey(from));
	queue.push_back(from);
	while (head < queue.size()) {
		const Position cur = queue[head++];
		for (const auto& d : kNbrOffsets) {
			const int32_t nx = static_cast<int32_t>(cur.x) + d[0];
			const int32_t ny = static_cast<int32_t>(cur.y) + d[1];
			if (nx < 1 || ny < 1 || nx > 65000 || ny > 65000) continue;
			const Position np(static_cast<uint16_t>(nx), static_cast<uint16_t>(ny), from.z);
			if (botnav::zCheb(from, np) > radius) continue;
			const uint64_t k = botTileKey(np);
			if (visited.count(k)) continue;
			if (visited.size() >= budget) return Position();
			visited.insert(k);
			if (!botSpliceWalkableAt(nx, ny, from.z)) continue;
			if (!wouldBeSeenByAnchor(np, margin) && !burstReservedTiles_.count(packPosU64(np))
			    && !isUnsafeWakeTile(bot, np) && !guard.refuses(&bot, np, guardRules)) {
				auto tile = g_game().map.getTile(np);
				const auto creatures = tile ? tile->getCreatures() : nullptr;
				if (tile && (!creatures || creatures->empty())) return np;
			}
			queue.push_back(np);
		}
	}
	return Position();
}

// #287: findInViewStagingTile across floors. The same BFS, but a walk-on floor change (stairs, ramps,
// holes: the portal graph's STAIRS/HOLE kinds) continues the flood on its landing floor, up to
// INVIEW_STAGE_MAX_DZ floors away. A dock pier or a depot storey is often entirely on screen on its
// own floor while the street one floor away is not. The tile found is reachable by construction;
// the walk back is planScopedWalk's (it plans the same floor hops).
Position BotEngine::findInViewStagingTileZ(BotState& bot, const Position& from, int32_t radius, uint32_t budget, int margin) {
	if (zGraph_.empty()) return Position();
	PlaceTally guard(this, PlacePath::INVIEW); // #32
	const uint8_t guardRules = wakePlaceRules(bot);
	std::unordered_map<uint64_t, Position> hop; // stair tile -> landing
	for (int32_t dz = -INVIEW_STAGE_MAX_DZ; dz <= INVIEW_STAGE_MAX_DZ; ++dz) {
		const int32_t fz = static_cast<int32_t>(from.z) + dz;
		if (fz < 0 || fz > 15) continue;
		zGraph_.forEachOnFloorNear(static_cast<uint8_t>(fz), from, radius, [&](uint32_t, const botnav::ZPortal& p) {
			if (p.kind != botnav::ZPortalKind::STAIRS && p.kind != botnav::ZPortalKind::HOLE) return;
			if (p.landingForced || std::abs(static_cast<int32_t>(p.landing.z) - static_cast<int32_t>(from.z)) > INVIEW_STAGE_MAX_DZ) return;
			hop.emplace(botTileKey(p.pos), p.landing);
		});
	}
	std::unordered_set<uint64_t> visited;
	std::vector<Position> queue;
	size_t head = 0;
	visited.insert(botTileKey(from));
	queue.push_back(from);
	auto candidate = [&](const Position& np) {
		if (np.z == from.z) return false; // the same-floor search already found none there
		if (wouldBeSeenByAnchor(np, margin) || burstReservedTiles_.count(packPosU64(np)) || isUnsafeWakeTile(bot, np)) return false;
		if (guard.refuses(&bot, np, guardRules)) return false;
		auto tile = g_game().map.getTile(np);
		const auto creatures = tile ? tile->getCreatures() : nullptr;
		return tile && (!creatures || creatures->empty());
	};
	// #312: the bot's virtual tile is itself a stair more often than not at the hubs that were held: a
	// route waypoint or POI on the floor change (the Venore temple's (32953,32077,7) up-stair, the Thais
	// depot's z5 down-stair). The flood below only hops when it steps ONTO a stair from a neighbour, and
	// it never steps back onto `from`, so that stair -- often the room's only way out -- was never taken.
	if (auto h = hop.find(botTileKey(from)); h != hop.end()) {
		const Position land = h->second;
		if (botnav::zCheb(from, land) <= radius && visited.insert(botTileKey(land)).second) {
			if (candidate(land)) return land;
			queue.push_back(land);
		}
	}
	while (head < queue.size()) {
		const Position cur = queue[head++];
		for (const auto& d : kNbrOffsets) {
			const int32_t nx = static_cast<int32_t>(cur.x) + d[0];
			const int32_t ny = static_cast<int32_t>(cur.y) + d[1];
			if (nx < 1 || ny < 1 || nx > 65000 || ny > 65000) continue;
			const Position np(static_cast<uint16_t>(nx), static_cast<uint16_t>(ny), cur.z);
			if (botnav::zCheb(from, np) > radius) continue;
			const uint64_t k = botTileKey(np);
			if (visited.count(k)) continue;
			if (visited.size() >= budget) return Position();
			visited.insert(k);
			if (auto h = hop.find(k); h != hop.end()) {
				// Stepping on the stair takes the bot to its landing: the flood goes on from there.
				const Position land = h->second;
				const uint64_t lk = botTileKey(land);
				if (visited.count(lk) || botnav::zCheb(from, land) > radius) continue;
				visited.insert(lk);
				if (candidate(land)) return land;
				queue.push_back(land);
				continue;
			}
			if (!botSpliceWalkableAt(nx, ny, cur.z)) continue;
			if (candidate(np)) return np;
			queue.push_back(np);
		}
	}
	return Position();
}

// ============================================================================
// #315 (1): teleport-only interiors. A room no walk leaves off screen (the Thais Adventurers' Guild,
// reached only by the Adventurer's Stone; any room a map teleport leads into) holds its dwellers while
// an anchor is inside. They may instead ARRIVE the way everyone arrives there: on the teleport's
// landing, with the stock teleport effect, then walk to where they were.
// ============================================================================
namespace {
// The walk-on flood of findInViewStagingTileZ (same floor + STAIRS/HOLE hops within
// INVIEW_STAGE_MAX_DZ, botSpliceWalkableAt), as a visitor. visit(pos) == true stops it.
// `closed` = the flood ran out of tiles without a walkable tile past `radius` and inside `budget`,
// i.e. nothing walks out of the room (only meaningful when visit never stopped it).
struct InViewFloodResult {
	size_t visited = 0;
	bool closed = true;
	bool stopped = false;
};
template <class Visit>
InViewFloodResult inViewFloodZ(const botnav::ZPortalGraph& g, const Position& from, int32_t radius, uint32_t budget, Visit&& visit) {
	InViewFloodResult out;
	std::unordered_map<uint64_t, Position> hop; // stair tile -> landing
	if (!g.empty()) {
		for (int32_t dz = -INVIEW_STAGE_MAX_DZ; dz <= INVIEW_STAGE_MAX_DZ; ++dz) {
			const int32_t fz = static_cast<int32_t>(from.z) + dz;
			if (fz < 0 || fz > 15) continue;
			g.forEachOnFloorNear(static_cast<uint8_t>(fz), from, radius + 1, [&](uint32_t, const botnav::ZPortal& p) {
				if (p.kind != botnav::ZPortalKind::STAIRS && p.kind != botnav::ZPortalKind::HOLE) return;
				if (p.landingForced) return;
				hop.emplace(botTileKey(p.pos), p.landing);
			});
		}
	}
	std::unordered_set<uint64_t> visited;
	std::vector<Position> queue;
	size_t head = 0;
	auto enter = [&](const Position& p) -> bool { // true = stop
		queue.push_back(p);
		out.visited++;
		if (visit(p)) {
			out.stopped = true;
			out.closed = false;
			return true;
		}
		return false;
	};
	visited.insert(botTileKey(from));
	if (enter(from)) return out;
	if (auto h = hop.find(botTileKey(from)); h != hop.end()) {
		const Position land = h->second;
		const bool farZ = std::abs(static_cast<int32_t>(land.z) - static_cast<int32_t>(from.z)) > INVIEW_STAGE_MAX_DZ;
		if (farZ || botnav::zCheb(from, land) > radius) {
			out.closed = false;
		} else if (visited.insert(botTileKey(land)).second && enter(land)) {
			return out;
		}
	}
	while (head < queue.size()) {
		const Position cur = queue[head++];
		for (const auto& d : kNbrOffsets) {
			const int32_t nx = static_cast<int32_t>(cur.x) + d[0];
			const int32_t ny = static_cast<int32_t>(cur.y) + d[1];
			if (nx < 1 || ny < 1 || nx > 65000 || ny > 65000) continue;
			const Position np(static_cast<uint16_t>(nx), static_cast<uint16_t>(ny), cur.z);
			const uint64_t k = botTileKey(np);
			if (visited.count(k)) continue;
			if (botnav::zCheb(from, np) > radius) {
				if (botSpliceWalkableAt(nx, ny, cur.z) || hop.count(k)) out.closed = false; // the room goes on
				continue;
			}
			if (visited.size() >= budget) {
				out.closed = false;
				return out;
			}
			visited.insert(k);
			if (auto h = hop.find(k); h != hop.end()) {
				const Position land = h->second;
				const bool farZ = std::abs(static_cast<int32_t>(land.z) - static_cast<int32_t>(from.z)) > INVIEW_STAGE_MAX_DZ;
				if (farZ || botnav::zCheb(from, land) > radius) {
					out.closed = false;
					continue;
				}
				if (!visited.insert(botTileKey(land)).second) continue;
				if (enter(land)) return out;
				continue;
			}
			if (!botSpliceWalkableAt(nx, ny, cur.z)) continue;
			if (enter(np)) return out;
		}
	}
	return out;
}

// TELEPORT portals of the graph by the chunk of their LANDING (the graph indexes by source). Built on
// first use; rebuilt when the graph object changes (a reload builds a fresh engine and graph anyway).
struct InViewTpLandingIndex {
	const void* stamp = nullptr;
	size_t n = 0;
	std::unordered_map<uint64_t, std::vector<uint32_t>> byChunk;
};
InViewTpLandingIndex s_inViewTpLandings;
constexpr int32_t kTpLandChunk = 64;
uint64_t tpLandChunkKey(int32_t z, int32_t cx, int32_t cy) {
	return (static_cast<uint64_t>(z) << 40) | (static_cast<uint64_t>(cx) << 20) | static_cast<uint64_t>(cy);
}
const InViewTpLandingIndex& inViewTpLandingIndex(const botnav::ZPortalGraph& g) {
	auto& ix = s_inViewTpLandings;
	const void* stamp = g.portals().empty() ? nullptr : static_cast<const void*>(g.portals().data());
	if (ix.stamp == stamp && ix.n == g.size()) return ix;
	ix.byChunk.clear();
	ix.stamp = stamp;
	ix.n = g.size();
	for (uint32_t i = 0; i < g.size(); ++i) {
		const auto& p = g.at(i);
		if (p.kind != botnav::ZPortalKind::TELEPORT) continue;
		ix.byChunk[tpLandChunkKey(p.landing.z, p.landing.x / kTpLandChunk, p.landing.y / kTpLandChunk)].push_back(i);
	}
	return ix;
}
template <class F>
void forEachTpLandingNear(const botnav::ZPortalGraph& g, const Position& c, int32_t radius, F&& f) {
	const auto& ix = inViewTpLandingIndex(g);
	if (ix.byChunk.empty()) return;
	for (int32_t dz = -INVIEW_STAGE_MAX_DZ; dz <= INVIEW_STAGE_MAX_DZ; ++dz) {
		const int32_t z = static_cast<int32_t>(c.z) + dz;
		if (z < 0 || z > 15) continue;
		const int32_t cx1 = std::max(0, static_cast<int32_t>(c.x) - radius) / kTpLandChunk;
		const int32_t cx2 = (static_cast<int32_t>(c.x) + radius) / kTpLandChunk;
		const int32_t cy1 = std::max(0, static_cast<int32_t>(c.y) - radius) / kTpLandChunk;
		const int32_t cy2 = (static_cast<int32_t>(c.y) + radius) / kTpLandChunk;
		for (int32_t cx = cx1; cx <= cx2; ++cx) {
			for (int32_t cy = cy1; cy <= cy2; ++cy) {
				auto it = ix.byChunk.find(tpLandChunkKey(z, cx, cy));
				if (it == ix.byChunk.end()) continue;
				for (uint32_t idx : it->second) {
					const auto& p = g.at(idx);
					if (botnav::zCheb(c, p.landing) <= radius) f(p);
				}
			}
		}
	}
}
// Script teleports (an action/MoveEvent teleportTo, not a map teleport item): their landings are not
// in the portal graph. The Adventurer's Stone (adventurers_stone.lua) is the one that leads into a
// room nothing else reaches.
struct InViewScriptArrival { Position landing; const char* via; };
constexpr InViewScriptArrival kInViewScriptArrivals[] = {
	{ kAdventurerStoneDest, "adventurers-stone" },
};
} // namespace

BotEngine::InViewTpArrival BotEngine::findInViewTeleportArrival(BotState& bot, const Position& from, int32_t radius, uint32_t budget) {
	InViewTpArrival out;
	const int64_t now = OTSYS_TIME();
	struct Cand { Position landing; std::string via; };
	std::unordered_map<uint64_t, Cand> cands;
	bool anyCooling = false;
	auto consider = [&](const Position& landing, std::string via) {
		if (landing.x == 0 || botnav::zCheb(from, landing) > radius) return;
		if (std::abs(static_cast<int32_t>(landing.z) - static_cast<int32_t>(from.z)) > INVIEW_STAGE_MAX_DZ) return;
		if (auto cd = s_inViewTpArriveNext.find(packPosU64(landing)); cd != s_inViewTpArriveNext.end() && now < cd->second) {
			anyCooling = true;
			return;
		}
		cands.emplace(botTileKey(landing), Cand { landing, std::move(via) });
	};
	for (const auto& sa : kInViewScriptArrivals) {
		consider(sa.landing, sa.via);
	}
	forEachTpLandingNear(zGraph_, from, radius, [&](const botnav::ZPortal& p) {
		// A watcher who sees the teleport's SOURCE would see nobody step on it: not an arrival then.
		if (wouldBeSeenByAnchor(p.pos, WAKE_VISIBLE_MARGIN)) return;
		consider(p.landing, fmt::format("teleport@({},{},{})", p.pos.x, p.pos.y, p.pos.z));
	});
	if (cands.empty()) {
		out.cooling = anyCooling;
		return out;
	}
	PlaceTally guard(this, PlacePath::INVIEW); // #32
	const uint8_t guardRules = wakePlaceRules(bot);
	auto placeable = [&](const Position& p) {
		if (burstReservedTiles_.count(packPosU64(p)) || isUnsafeWakeTile(bot, p)) return false;
		if (guard.refuses(&bot, p, guardRules)) return false;
		const auto tile = g_game().map.getTile(p);
		if (!tile) return false;
		const auto cs = tile->getCreatures();
		return !cs || cs->empty();
	};
	inViewFloodZ(zGraph_, from, radius, budget, [&](const Position& p) {
		const auto it = cands.find(botTileKey(p));
		if (it == cands.end()) return false;
		const Position& landing = it->second.landing;
		Position at;
		if (placeable(landing)) {
			at = landing;
		} else {
			// Someone stands on the landing: arrive beside it, as the client shows a stacked arrival.
			for (const auto& d : kNbrOffsets) {
				const Position n(static_cast<uint16_t>(landing.x + d[0]), static_cast<uint16_t>(landing.y + d[1]), landing.z);
				if (botSpliceWalkableAt(n.x, n.y, n.z) && placeable(n)) {
					at = n;
					break;
				}
			}
		}
		if (at.x == 0) return false;
		out.at = at;
		out.landing = landing;
		out.via = it->second.via;
		return true;
	});
	if (out.at.x == 0) out.cooling = anyCooling;
	return out;
}

std::string BotEngine::inViewTpScan(const std::string& args) {
	// `inview tpscan [x,y,z [radius]]`: every teleport landing (all, or those within `radius` of x,y,z)
	// whose walk-on flood (INVIEW_TPARRIVE_RADIUS / _BUDGET) is closed -- a room only a teleport reaches. Landings inside an earlier flood
	// are not flooded again, so the cost is bounded by the tiles explored, not landings x tiles.
	const int64_t t0 = botMonoMs();
	Position centre;
	int32_t boxRadius = 0;
	{
		int32_t x = 0, y = 0, z = 0, r = 0;
		const int n = std::sscanf(args.c_str(), " %d,%d,%d %d", &x, &y, &z, &r);
		if (n >= 3) {
			centre = Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
			boxRadius = n >= 4 && r > 0 ? r : 200;
		}
	}
	struct L { Position landing; std::string via; };
	std::vector<L> landings;
	for (const auto& sa : kInViewScriptArrivals) {
		landings.push_back({ sa.landing, sa.via });
	}
	for (uint32_t i = 0; i < zGraph_.size(); ++i) {
		const auto& p = zGraph_.at(i);
		if (p.kind != botnav::ZPortalKind::TELEPORT) continue;
		landings.push_back({ p.landing, fmt::format("teleport@({},{},{})", p.pos.x, p.pos.y, p.pos.z) });
	}
	std::unordered_set<uint64_t> covered;
	std::unordered_map<uint64_t, size_t> landingAt; // tile key -> how many landings land there
	for (const auto& l : landings) landingAt[botTileKey(l.landing)]++;
	size_t scanned = 0, closed = 0, open = 0;
	std::string out;
	for (const auto& l : landings) {
		if (centre.x != 0 && (l.landing.z != centre.z || botnav::zCheb(centre, l.landing) > boxRadius)) continue;
		if (!botSpliceWalkableAt(l.landing.x, l.landing.y, l.landing.z)) continue; // a landing nobody stands on
		if (covered.count(botTileKey(l.landing))) continue;
		scanned++;
		size_t inRoom = 0;
		const auto r = inViewFloodZ(zGraph_, l.landing, INVIEW_TPARRIVE_RADIUS, INVIEW_TPARRIVE_BUDGET, [&](const Position& p) {
			const uint64_t k = botTileKey(p);
			covered.insert(k);
			if (auto it = landingAt.find(k); it != landingAt.end()) inRoom += it->second;
			return false;
		});
		if (!r.closed) {
			open++;
			continue;
		}
		closed++;
		botlog::debug("[INVIEW] tpscan closed landing=({},{},{}) via={} tiles={} landings={}", l.landing.x, l.landing.y,
			l.landing.z, l.via, r.visited, inRoom);
		if (closed <= 40) {
			out += fmt::format("\n  ({},{},{}) via={} tiles={} landings={}", l.landing.x, l.landing.y, l.landing.z, l.via,
				r.visited, inRoom);
		}
	}
	const std::string head = fmt::format("[INVIEW] tpscan landings={} scanned={} closed={} open={} radius={} took={}ms{}",
		landings.size(), scanned, closed, open, INVIEW_TPARRIVE_RADIUS, botMonoMs() - t0,
		centre.x != 0 ? fmt::format(" box=({},{},{})+{}", centre.x, centre.y, centre.z, boxRadius) : "");
	botlog::debug("{}", head);
	return head + out + (closed > 40 ? "\n  ... (journal has all)" : "");
}

// #32: the tp-room tile set for the placement guard. The `inview tpscan` definition (a teleport landing
// whose walk-on flood is closed), built in time slices from tickPlaceGuard: the one-shot scan measured
// 628 ms for 861 landings, far too long for one dispatcher cycle. Script arrivals (the Adventurer's
// Stone hall) are left out on purpose: a hub people expect company in.
bool BotEngine::stepTpRoomBuild(uint64_t budgetUs) {
	auto& b = tpRoomBuild_;
	if (b.done) return true;
	const uint64_t t0 = botMonoUs();
	if (!b.started) {
		b.started = true;
		for (uint32_t i = 0; i < zGraph_.size(); ++i) {
			const auto& p = zGraph_.at(i);
			if (p.kind == botnav::ZPortalKind::TELEPORT) b.landings.push_back(p.landing);
		}
	}
	while (b.next < b.landings.size()) {
		const Position l = b.landings[b.next++];
		if (!botSpliceWalkableAt(l.x, l.y, l.z) || b.covered.count(botTileKey(l))) continue;
		std::vector<uint64_t> room;
		const auto r = inViewFloodZ(zGraph_, l, INVIEW_TPARRIVE_RADIUS, INVIEW_TPARRIVE_BUDGET, [&](const Position& p) {
			const uint64_t k = botTileKey(p);
			b.covered.insert(k);
			room.push_back(k);
			return false;
		});
		if (r.closed) {
			b.rooms++;
			tpRoomTiles_.insert(room.begin(), room.end());
		}
		if (botMonoUs() - t0 >= budgetUs) break;
	}
	b.us += botMonoUs() - t0;
	if (b.next >= b.landings.size()) {
		b.done = true;
		botlog::debug("[PLACE_GUARD] tp-room index landings={} rooms={} tiles={} took={}us (sliced)", b.landings.size(), b.rooms,
			tpRoomTiles_.size(), b.us);
		b.landings.clear();
		b.landings.shrink_to_fit();
		std::unordered_set<uint64_t>().swap(b.covered);
	}
	return b.done;
}

// #32: the Dawnport islands. A flood from the temples of towns 1 (Dawnport Tutorial) and 2 (Dawnport)
// over zFloodPassableAt, crossing floors through every walk-on / use portal of the graph but never a
// teleport (Dawnport is an island: nothing walks off it). Bounded by the DP_BOX so a mistake cannot
// paint the mainland; the log line gives the extent for a sanity check.
void BotEngine::buildDawnportRegion() {
	const uint64_t t0 = botMonoUs();
	dawnportBits_.assign((static_cast<size_t>(16) * DP_BOX_H * DP_BOX_W + 63) / 64, 0);
	dawnportTiles_ = 0;
	auto inBox = [](const Position& p) {
		const int32_t x = static_cast<int32_t>(p.x) - DP_BOX_X0, y = static_cast<int32_t>(p.y) - DP_BOX_Y0;
		return x >= 0 && y >= 0 && x < DP_BOX_W && y < DP_BOX_H && p.z <= 15;
	};
	auto bitOf = [](const Position& p) {
		return (static_cast<size_t>(p.z) * DP_BOX_H + static_cast<size_t>(static_cast<int32_t>(p.y) - DP_BOX_Y0)) * DP_BOX_W
			+ static_cast<size_t>(static_cast<int32_t>(p.x) - DP_BOX_X0);
	};
	auto test = [&](const Position& p) { const size_t b = bitOf(p); return (dawnportBits_[b >> 6] >> (b & 63)) & 1ULL; };
	auto set = [&](const Position& p) { const size_t b = bitOf(p); dawnportBits_[b >> 6] |= (1ULL << (b & 63)); dawnportTiles_++; };
	std::unordered_map<uint64_t, Position> hop;
	for (uint32_t i = 0; i < zGraph_.size(); ++i) {
		const auto& p = zGraph_.at(i);
		if (p.kind == botnav::ZPortalKind::TELEPORT || p.kind == botnav::ZPortalKind::INFERRED) continue;
		if (!inBox(p.pos)) continue;
		hop.emplace(botTileKey(p.pos), p.landing);
	}
	std::vector<Position> queue;
	for (uint32_t townId : { 1u, 2u }) {
		const auto town = g_game().map.towns.getTown(townId);
		if (!town) continue;
		const Position t = town->getTemplePosition();
		if (t.x == 0 || !inBox(t) || test(t)) continue;
		set(t);
		queue.push_back(t);
	}
	int32_t minX = INT32_MAX, minY = INT32_MAX, maxX = 0, maxY = 0;
	uint32_t edge = 0;
	size_t head = 0;
	while (head < queue.size()) {
		const Position cur = queue[head++];
		minX = std::min<int32_t>(minX, cur.x);
		maxX = std::max<int32_t>(maxX, cur.x);
		minY = std::min<int32_t>(minY, cur.y);
		maxY = std::max<int32_t>(maxY, cur.y);
		auto push = [&](const Position& np) {
			if (!inBox(np)) {
				edge++;
				return;
			}
			if (test(np)) return;
			set(np);
			queue.push_back(np);
		};
		if (auto h = hop.find(botTileKey(cur)); h != hop.end()) push(h->second);
		for (const auto& d : kNbrOffsets) {
			const Position np(static_cast<uint16_t>(static_cast<int32_t>(cur.x) + d[0]),
				static_cast<uint16_t>(static_cast<int32_t>(cur.y) + d[1]), cur.z);
			if (!inBox(np)) {
				if (zFloodPassableAt(np.x, np.y, np.z)) edge++;
				continue;
			}
			if (test(np)) continue;
			if (hop.count(botTileKey(np)) || zFloodPassableAt(np.x, np.y, np.z)) push(np);
		}
	}
	botlog::debug("[PLACE_GUARD] dawnport region tiles={} bbox=({},{})-({},{}) boxEdgeHits={} portals={} took={}us", dawnportTiles_,
		minX, minY, maxX, maxY, edge, hop.size(), botMonoUs() - t0);
	if (dawnportTiles_ == 0) dawnportBits_.assign(1, 0); // no temples: keep "built" (non-empty), match nothing
}

// ============================================================================
// BOT_ROUTE_SPLICE — the pass itself. Lives in this TU because botSpliceStepDist and
// botSpliceWalkableAt are file-scope here, exactly as getRoamRegion lives here for LocalReach.
// ============================================================================

// Tuning. In the source rather than config.lua on purpose: this corrects authored routes that walk
// into a temple and straight back out, and there is no deployment in which we want that walk back.
// `inline`, not bare `static` — per CLAUDE.md a file-scope `static` in a shared header forks per
// TU. These are constexpr and immutable so a fork would be harmless, but the codebase has one rule
// here and this follows it.
inline constexpr bool     BOT_SPLICE_ENABLED    = true;
inline constexpr int32_t  BOT_SPLICE_MAX_GAP    = 10;  // furthest same-floor jump we will bless
inline constexpr int32_t  BOT_SPLICE_MIN_SAVE   = 8;   // authored cost the jump must actually save
inline constexpr int32_t  BOT_SPLICE_LOOKAHEAD  = 8;   // waypoints scanned ahead for a return
inline constexpr int32_t  BOT_SPLICE_Z_PENALTY  = 8;   // modelled cost of one floor change
inline constexpr int32_t  BOT_SPLICE_DIRECTNESS = 2;   // gap walk may cost at most 2x its straight line
inline constexpr uint32_t BOT_SPLICE_BUDGET     = 600; // BFS cell ceiling; (2*10+1)^2 = 441

namespace {

// A waypoint is "plain" if removing it, or anchoring a jump on it, loses nothing. Every other type
// does work — USE_WITH, LADDER, ROPE, HOLE, DOOR, ACTION, LEVITATE_*, MACHETE, NPC_INTERACT,
// TELEPORT — and a non-empty extraData carries a side effect even on a NODE/STAND (the shrine
// return marker followWaypoints stamps, and the ice-fishing markers).
//
// The ANCHORS must be plain too, not merely the interior. Otherwise a window ending at a USE_WITH
// could elide the positioning STAND placed immediately before it — Farmine has exactly that shape
// (stand 32991,31539,1 then use_with 32992,31539,1).
bool botSpliceWpPlain(const Waypoint& w) {
	return (w.type == WaypointType::NODE || w.type == WaypointType::STAND)
		&& w.itemId == 0 && w.extraData.empty();
}

// What the authored route pays to walk W[k] -> W[k+1]. A floor change is not free: the FC state
// machine has to find a stair, step on it, and sit out zChangeGraceMs.
int32_t botSpliceLegCost(const Waypoint& a, const Waypoint& b) {
	return botnav::zCheb(a.pos, b.pos) + (a.pos.z != b.pos.z ? BOT_SPLICE_Z_PENALTY : 0);
}

} // namespace

// Elide z-excursion detours from a city-route waypoint list, in place. Returns the number of
// waypoints removed; appends one line per accepted splice to outLog and one per declined window to
// rejectLog (both optional — the audit command passes them, the runtime path passes outLog only).
//
// W[0] and W[n-1] are structurally safe: they can only ever be anchors, never interior, so a
// caller's "this route starts at src and ends at dst" contract survives untouched.
//
// Scanning is shortest-jump-first (smallest qualifying j, not largest). That keeps each
// unwaypointed gap as short as it can be, which minimises the surface on which this probe and the
// real walker can disagree.
size_t BotEngine::spliceRouteDetours(std::vector<Waypoint>& wps, const std::string& tag,
                                     std::vector<std::string>* outLog,
                                     std::vector<std::string>* rejectLog) {
	if (!BOT_SPLICE_ENABLED || wps.size() < 3) {
		return 0;
	}
	size_t removed = 0;
	size_t i = 0;
	while (i + 2 < wps.size()) {
		const size_t limit = std::min(i + static_cast<size_t>(BOT_SPLICE_LOOKAHEAD), wps.size() - 1);
		for (size_t j = i + 2; j <= limit; j++) {
			const Waypoint& a = wps[i];
			const Waypoint& b = wps[j];
			// 1. same floor
			if (a.pos.z != b.pos.z) {
				continue;
			}
			// 3. anchors and interior must all be plain
			if (!botSpliceWpPlain(a) || !botSpliceWpPlain(b)) {
				continue;
			}
			bool interiorPlain = true;
			bool zExcursion = false;
			for (size_t k = i + 1; k < j; k++) {
				if (!botSpliceWpPlain(wps[k])) {
					interiorPlain = false;
					break;
				}
				if (wps[k].pos.z != a.pos.z) {
					zExcursion = true;
				}
			}
			if (!interiorPlain) {
				continue;
			}
			// 4. the span must actually LEAVE the floor and come back. This is the single biggest
			// scope reduction in the design: without it the pass also "shortcuts" same-floor
			// stretches, which is how it ends up straight-lining through Venore swamp and cutting
			// corners through Ankrahmun blocks. Measured over the authored data: 385 splices
			// without this line, 199 with it, and Thais drops from 19 to 0.
			if (!zExcursion) {
				continue;
			}
			// 2. close to each other
			const int32_t gap = botnav::zCheb(a.pos, b.pos);
			if (gap > BOT_SPLICE_MAX_GAP) {
				continue;
			}
			// 5. the jump must save real walking
			int32_t elided = 0;
			for (size_t k = i; k < j; k++) {
				elided += botSpliceLegCost(wps[k], wps[k + 1]);
			}
			if (elided - gap < BOT_SPLICE_MIN_SAVE) {
				continue;
			}

			// ---- 6. map-backed gates. Only windows that already passed 1-5 get here. ----
			//
			// LINE OF SIGHT WAS TRIED HERE AND REMOVED, on measurement. isSightClear looked like
			// the natural gate — it is Player-free, cheap, and it encodes "within visible
			// distance". Audited across all 19 towns it turned out to be pure false-negative:
			//
			//   320 windows  los=FAIL reach=FAIL   reachability rejects them anyway
			//    60 windows  los=ok   reach=FAIL   LOS PASSED an unwalkable gap
			//    16 windows  los=FAIL reach=ok     LOS the sole rejector  <-- all of them wrong
			//     2 windows  los=FAIL direct=FAIL  directness rejects them anyway
			//
			// Of the 16 it uniquely rejected, several had gapCost EXACTLY equal to their Chebyshev
			// distance — a dead-straight walk with no detour at all — and `/cavebot route` walked
			// one of them (Roshamuul depot~boat 33521,32364,7 -> 33515,32357,7) in 13 tiles. The
			// cause is that CONST_PROP_BLOCKPROJECTILE is the protobuf `unsight` flag
			// (items.cpp:227), so a parapet or window beside the line blocks SIGHT while the
			// 8-connected walk steps around it. Sight and passage are different questions, and it
			// is passage we needed. The 60 `los=ok reach=FAIL` rows are the same lesson inverted:
			// LOS would have been actively dangerous on its own.
			//
			// It is still COMPUTED in audit mode and reported, so the evidence stays visible and
			// nobody re-adds it as a gate on intuition.
			//
			// AUDIT MODE (rejectLog set) evaluates every gate rather than short-circuiting. The
			// runtime path short-circuits, which is right for speed and useless for diagnosis —
			// a short-circuiting audit is what hid this finding on the first run.
			const bool audit = (rejectLog != nullptr);
			// 6a: line of sight. CONST_PROP_BLOCKPROJECTILE is the protobuf `unsight` flag
			// (items.cpp:227), so this tests WALLS — not furniture, and not fences, railings or
			// water. It is emphatically NOT a walkability test on its own; 6b is what proves a walk
			// exists. What 6a uniquely catches is the jump straight across a building, which is
			// exactly the shape a route deliberately goes over or around.
			// 6a: a real same-floor walk exists, and it is cheaper than the detour it replaces.
			const int32_t gapCost = botSpliceStepDist(a.pos, b.pos, BOT_SPLICE_MAX_GAP, BOT_SPLICE_BUDGET);
			const bool reachOk = (gapCost >= 0);
			const bool saveOk = reachOk && (gapCost + BOT_SPLICE_MIN_SAVE <= elided);
			// 6b: directness. An 8-connected walk down a clear straight line costs exactly its
			// Chebyshev distance, so gapCost/gap is a true detour factor. This rejects "reachable,
			// but only by winding around inside the box".
			const bool directOk = reachOk && (gapCost <= gap * BOT_SPLICE_DIRECTNESS);
			if (audit && !(reachOk && saveOk && directOk)) {
				rejectLog->push_back(fmt::format(
					"{} [{}]->[{}] gap={} elided={} REJECT reach={} save={} direct={} (los={}, not a gate)",
					tag, i, j, gap, elided,
					reachOk ? fmt::format("{}", gapCost) : "FAIL",
					saveOk ? "ok" : "FAIL", directOk ? "ok" : "FAIL",
					g_game().map.isSightClear(a.pos, b.pos, true) ? "ok" : "FAIL"));
				continue;
			}
			if (!reachOk || !saveOk) {
				continue;
			}
			if (!directOk) {
				continue;
			}

			if (outLog) {
				std::string interior;
				for (size_t k = i + 1; k < j; k++) {
					if (!interior.empty()) {
						interior += ",";
					}
					interior += waypointTypeName(wps[k].type);
				}
				outLog->push_back(fmt::format(
					"{} [{}]({},{},{}) -> [{}]({},{},{}) gap={} cost={} elided={} cut={} interior={}",
					tag, i, a.pos.x, a.pos.y, a.pos.z, j, b.pos.x, b.pos.y, b.pos.z,
					gap, gapCost, elided, j - i - 1, interior));
			}
			wps.erase(wps.begin() + static_cast<std::ptrdiff_t>(i) + 1,
			          wps.begin() + static_cast<std::ptrdiff_t>(j));
			removed += j - i - 1;
			break;
		}
		// After an erase the kept anchor W[j] has slid down to index i+1, so advancing by one
		// resumes AT it either way — which is what lets a chained double-dip excursion get its own
		// window instead of being swallowed by the first one.
		i++;
	}
	return removed;
}

// Member wrappers so bot_nav.cpp can reach the anonymous-namespace implementations above.

// Doors ON the route, in walking order. `target` is usually a portal tile; if it sits inside a
// house, that house is whitelisted so the bot may enter to reach it — and so is the house the bot
// is currently standing in, so it can find its way back OUT. See zFindDoorsOnPathImpl.
bool BotEngine::zFindDoorsOnPath(const Position& from, const Position& target, uint32_t botLevel, std::vector<Position>& outDoors,
                                 bool* outGateRefused, bool* outBudgetExhausted) {
	const uint32_t allowedHouse = zHouseIdAt(target.x, target.y, target.z);
	const uint32_t fromHouse = zHouseIdAt(from.x, from.y, from.z);
	return zFindDoorsOnPathImpl(from, target, Z_DOOR_BRIDGE_RADIUS, Z_DOOR_BRIDGE_BUDGET,
	                            allowedHouse, fromHouse, botLevel, outDoors, outBudgetExhausted, outGateRefused);
}

// Scoped route planner's same-floor leg query: is `target` reachable on this floor when every
// openable door is treated as open, and which doors does the route cross?
//
// Two answers from one bounded BFS. False may mean either an exhausted frontier or an
// unfinished search at the node budget. Preserve that cause alongside the cached boolean.
// A closed frontier can require floor hops even at the same z. Running this is cheaper than asking
// zPlanFullRoute first, because that pays for two reachability floods before it can say the same
// thing, and this hands back the door list as a by-product.
//
// Shared across bots and cached on the (from,to) pair. The BFS is a pure function of those two
// tiles plus the map and current door states; it carries none of the per-bot coupling that keeps
// finished ROUTES uncacheable (portal blacklist, just-used-portal guard).
bool BotEngine::plannerLegDoors(const Position& from, const Position& target, uint32_t botLevel, std::vector<Position>& outDoors,
                                bool bypassCache, bool* budgetExhausted) {
	outDoors.clear();
	if (budgetExhausted) *budgetExhausted = false;
	if (from.z != target.z) {
		return false;
	}
	const uint64_t fk = botTileKey(from);
	const uint64_t tk = botTileKey(target);
	// Hash-combine, then verify from/to on hit — so a collision can never serve another leg's
	// doors, which would send a bot to open a door nowhere near its route.
	// #341: the level too -- a level door makes the answer depend on it. `from` is the bot's own tile,
	// so two bots rarely share a pair anyway.
	const uint64_t key = (fk * 1000003ULL ^ (tk + 0x9e3779b97f4a7c15ULL + (fk << 6) + (fk >> 2))) + botLevel * 0x100000001B3ULL;
	const int64_t now = OTSYS_TIME();

	auto it = s_doorPathCache.find(key);
	if (it != s_doorPathCache.end()) {
		if (bypassCache && it->second.from == from && it->second.to == target && it->second.level == botLevel) {
			s_doorPathCache.erase(it); // stale by assumption — the walk it produced just failed
			it = s_doorPathCache.end();
		}
	}
	if (it != s_doorPathCache.end()) {
		if (it->second.expiry > now && it->second.from == from && it->second.to == target && it->second.level == botLevel) {
			s_doorPathHits++;
			outDoors = it->second.doors;
			if (budgetExhausted) *budgetExhausted = it->second.budgetExhausted;
			return it->second.reachable;
		}
		s_doorPathCache.erase(it); // expired, or a collision on another pair
	}
	s_doorPathMisses++;

	// Both house ids are pure functions of `from`/`target`, and the cache above re-verifies that
	// exact pair on every hit — so admitting a second house cannot make a cached answer apply to a
	// route it was not computed for.
	const uint32_t allowedHouse = zHouseIdAt(target.x, target.y, target.z);
	const uint32_t fromHouse = zHouseIdAt(from.x, from.y, from.z);
	bool exhausted = false;
	const bool reachable = zFindDoorsOnPathImpl(from, target, PLANNER_LEG_RADIUS, PLANNER_LEG_BUDGET,
	                                            allowedHouse, fromHouse, botLevel, outDoors, &exhausted);

	// Cheap bound: drop the whole table rather than tracking LRU. Entries are 60s-lived and this
	// runs for two rare callers, so a wipe costs one extra BFS for whoever asks next.
	if (s_doorPathCache.size() >= DOOR_PATH_CACHE_MAX) {
		s_doorPathCache.clear();
	}
	DoorPathEntry e;
	e.from = from;
	e.to = target;
	e.level = botLevel;
	e.doors = outDoors;
	e.reachable = reachable;
	e.budgetExhausted = exhausted;
	e.expiry = now + DOOR_PATH_TTL_MS;
	s_doorPathCache.emplace(key, std::move(e));
	if (budgetExhausted) *budgetExhausted = exhausted;
	return reachable;
}

// Kept for goToWithDoors' same-floor callers: the FIRST door on the route, or false if the route
// is clear. Now backed by the path reconstruction, so it can no longer point at a door off to the
// side that the bot was never going to walk past.
bool BotEngine::zFindBlockingDoor(const Position& from, const Position& target, uint32_t botLevel, Position& outDoor) {
	std::vector<Position> doors;
	if (!zFindDoorsOnPath(from, target, botLevel, doors) || doors.empty()) {
		return false;
	}
	outDoor = doors.front();
	return true;
}

// ============================================================================
// #344: level-door gates (bot_levelgate.hpp)
// ============================================================================

// Built at the end of buildZPortalGraph (fresh build and cache load alike) from the level doors the
// sweep collected, the flood bitmap (every door open, level doors walled by the builder) and the
// portal graph. Seeds of WORLD: every temple and every boat / carpet arrival point, so a small boat
// island with a level door into a big dungeon is the outside, not a room behind that door.
// Hunts: an enabled hunt whose authored route WALKS into a gated room gets its levelMin raised to the
// gate, so no picker (live, virtual or party; they all test levelMin) hands it to an under-level bot.
void BotEngine::buildLevelGate() {
	const int64_t t0 = botMonoMs();
	levelGate_.clear();
	levelGatePortalRoom_.clear();
	levelGatePortalMaxReq_ = 0;
	levelGateComputed_ = false;
	levelGateFromCache_ = false;
	levelGateKey_ = 0;
	// Stairs, ladders and holes inside a house: no route of somebody who neither starts nor ends in that house uses
	// them (zPlanFullRoute).
	zPortalHouse_.assign(zGraph_.size(), 0);
	size_t inHouses = 0;
	for (size_t i = 0; i < zGraph_.size(); ++i) {
		const auto& p = zGraph_.portals()[i];
		const uint32_t at = zHouseIdAt(p.pos.x, p.pos.y, p.pos.z);
		zPortalHouse_[i] = at != 0 ? at : zHouseIdAt(p.landing.x, p.landing.y, p.landing.z);
		inHouses += zPortalHouse_[i] != 0 ? 1 : 0;
	}
	botlog::debug("[ZGRAPH] {} of {} portals are inside a house", inHouses, zGraph_.size());
	if (zLevelDoors_.empty() || !zGraphReady_) {
		botlog::debug("[LEVEL_GATE] no level doors collected ({} portals): index empty", zGraph_.size());
		levelGateCached_.clear();
		levelGateCachedKey_ = 0;
		return;
	}
	std::vector<botnav::LevelGatePortal> portals;
	portals.reserve(zGraph_.size());
	for (const auto& p : zGraph_.portals()) {
		portals.push_back(botnav::LevelGatePortal { p.pos.x, p.pos.y, p.pos.z, p.landing.x, p.landing.y, p.landing.z });
	}
	std::vector<botnav::LevelDoor> seeds;
	for (const auto& [id, town] : g_game().map.towns.getTowns()) {
		if (town) {
			const Position tp = town->getTemplePosition();
			seeds.push_back(botnav::LevelDoor { tp.x, tp.y, tp.z, 0 });
		}
	}
	for (const auto& [townId, list] : travelPositions_) {
		for (const auto& [pos, name] : list) {
			seeds.push_back(botnav::LevelDoor { pos.x, pos.y, pos.z, 0 });
		}
	}
	std::sort(seeds.begin(), seeds.end(), [](const botnav::LevelDoor& a, const botnav::LevelDoor& b) {
		return std::tie(a.x, a.y, a.z) < std::tie(b.x, b.y, b.z);
	});
	// #346: the scripted crossings the authored routes use (Yalahar quarter gates, levers, elevators,
	// machete grass), as links the floods cross (bot_levelgate.hpp buildLevelGateLinks). Every enabled
	// hunt (travel_to, the lap + its first row, travel_from: one list, as for the hunt check below) and
	// every authored city route. botnavsim levelrooms --authored builds the same list from the CSVs.
	std::vector<botnav::LevelGatePortal> links;
	botnav::LevelGateLinkStats linkStats;
	const int64_t tLinks = botMonoMs();
	{
		auto kindOf = [](WaypointType t) -> uint8_t {
			switch (t) {
				case WaypointType::NODE:
				case WaypointType::STAND:
				case WaypointType::DOOR:
					return botnav::LG_ROW_WALK;
				case WaypointType::USE_WITH:
				case WaypointType::ACTION:
				case WaypointType::MACHETE:
					return botnav::LG_ROW_CROSS;
				default:
					return botnav::LG_ROW_OTHER;
			}
		};
		std::vector<std::vector<botnav::LevelGateRow>> routes;
		auto addRows = [&](std::vector<botnav::LevelGateRow>& r, const std::vector<Waypoint>& wps) {
			for (const auto& w : wps) {
				r.push_back(botnav::LevelGateRow { w.pos.x, w.pos.y, w.pos.z, kindOf(w.type) });
			}
		};
		for (const auto& script : huntScripts_) {
			if (!script.enabled) {
				continue;
			}
			auto& r = routes.emplace_back();
			addRows(r, script.travelToWaypoints);
			addRows(r, script.patrolWaypoints);
			if (!script.patrolWaypoints.empty()) {
				addRows(r, { script.patrolWaypoints.front() });
			}
			addRows(r, script.travelFromWaypoints);
		}
		for (const auto& [townId, graph] : cityRouteGraphs_) {
			for (const auto& [src, dsts] : graph.pairs) {
				for (const auto& [dst, wps] : dsts) {
					addRows(routes.emplace_back(), wps);
				}
			}
		}
		auto isDoorCell = [](int32_t x, int32_t y, int32_t z) {
			const ZCell c = zCellAt(x, y, z);
			if (c.tile) {
				if (const auto* items = c.tile->getItemList()) {
					for (const auto& item : *items) {
						if (BotEngine::getDoorTable().count(item->getID())) {
							return true;
						}
					}
				}
				return false;
			}
			if (c.cached) {
				for (const auto& it : c.cached->items) {
					if (BotEngine::getDoorTable().count(it->id)) {
						return true;
					}
				}
			}
			return false;
		};
		links = botnav::buildLevelGateLinks(routes, zLevelDoors_, [](int32_t x, int32_t y, int32_t z) { return zFloodPassableFast(x, y, z); },
			isDoorCell, linkStats);
		botlog::debug("[LEVEL_GATE] links: routes={} crossings={} links={} noSide={} onDoor={} nearLevelDoor={} far={} sideUnreached={} "
			"throughDoor={} onFoot={} dup={} in {} ms",
			routes.size(), linkStats.crossings, linkStats.links, linkStats.noSide, linkStats.onDoor, linkStats.nearLevelDoor, linkStats.farLinks,
			linkStats.sideUnreached, linkStats.throughDoor, linkStats.onFoot, linkStats.dup, botMonoMs() - tLinks);
	}
	// #346 item 1: the index is a pure function of these inputs and the bitmap, so the zgraph cache keeps it
	// under their hash and a warm boot adopts it (~1.1 s of floods saved).
	levelGateKey_ = botnav::levelGateInputKey(zLevelDoors_, portals, seeds, links, LEVEL_GATE_FLOOD_BUDGET)
		^ (zPass_.passableCells() * 0x9E3779B97F4A7C15ull) ^ (static_cast<uint64_t>(zPass_.blockCount()) << 17);
	const int64_t tIndex = botMonoMs();
	if (levelGateCached_.built && levelGateCachedKey_ == levelGateKey_) {
		levelGate_ = std::move(levelGateCached_);
		levelGateFromCache_ = true;
	} else {
		if (levelGateCached_.built) {
			botlog::debug("[LEVEL_GATE] cached index key {:016x} != inputs {:016x}: rebuilding", levelGateCachedKey_, levelGateKey_);
		}
		botnav::buildLevelGateIndex(zLevelDoors_, portals, seeds,
			[](int32_t x, int32_t y, int32_t z) { return zFloodPassableFast(x, y, z); }, LEVEL_GATE_FLOOD_BUDGET, levelGate_, links);
		levelGateComputed_ = true;
	}
	const int64_t indexMs = botMonoMs() - tIndex;
	levelGateCached_.clear();
	levelGateCachedKey_ = 0;
	// Per-portal room table for the planner's exclude hook (zPlanFullRoute), and the highest gate any
	// portal sits behind: a bot at or above it skips the hook entirely.
	levelGatePortalRoom_.assign(zGraph_.size(), 0);
	levelGatePortalMaxReq_ = 0;
	for (size_t i = 0; i < zGraph_.size(); ++i) {
		const auto& pp = zGraph_.at(static_cast<uint32_t>(i)).pos;
		if (auto it = levelGate_.portalRoom.find(botnav::lgKey(pp.x, pp.y, pp.z)); it != levelGate_.portalRoom.end()) {
			levelGatePortalRoom_[i] = it->second;
			levelGatePortalMaxReq_ = std::max<uint32_t>(levelGatePortalMaxReq_, levelGate_.reqOf(it->second));
		}
	}
	levelGateBuildMs_ = botMonoMs() - t0;
	botlog::debug("[LEVEL_GATE] {}: doors={} links={} floods={} worldSides={} seeded={} regions={} unreached={} gatedRooms={} "
		"gatedCells={} portals={} visited={} budget={} key={:016x} index {} ms, total {} ms",
		levelGateFromCache_ ? "loaded from cache" : "built", levelGate_.doors, levelGate_.links, levelGate_.floods, levelGate_.worldSides,
		levelGate_.seededWorld, levelGate_.regions, levelGate_.unreachedRegions, levelGate_.gatedRooms, levelGate_.cellRoom.size(),
		levelGate_.portalRoom.size(), levelGate_.visited, LEVEL_GATE_FLOOD_BUDGET, levelGateKey_, indexMs, levelGateBuildMs_);

	// Hunts whose route walks into a gated room.
	uint32_t raised = 0, gatedHunts = 0;
	std::vector<botnav::LevelGateStep> steps;
	for (auto& script : huntScripts_) {
		steps.clear();
		auto add = [&](const std::vector<Waypoint>& wps) {
			for (const auto& w : wps) {
				const bool mech = w.type != WaypointType::NODE && w.type != WaypointType::STAND && w.type != WaypointType::DOOR;
				steps.push_back(botnav::LevelGateStep { w.pos.x, w.pos.y, w.pos.z, levelGateRoomOf(w.pos), mech });
			}
		};
		add(script.travelToWaypoints);
		add(script.patrolWaypoints);
		if (!script.patrolWaypoints.empty()) {
			add({ script.patrolWaypoints.front() }); // the lap is cyclic
		}
		add(script.travelFromWaypoints);
		size_t worst = 0;
		const uint16_t gate = botnav::levelGateOfRoute(levelGate_, steps, &worst);
		if (gate == 0) {
			continue;
		}
		++gatedHunts;
		// #328 item 5: a hard gate for the party team gate too (the #508 tolerance never admits a member
		// below a level door).
		auto& hard = huntGateLevel_[script.id];
		hard = std::max(hard, gate);
		if (gate > script.levelMin) {
			++raised;
			botlog::debug("[LEVEL_GATE] hunt {} '{}' levelMin {} -> {} (route row {} ({},{},{}) walks into a level-{} room)",
				script.id, script.name, script.levelMin, gate, worst + 1, steps[worst].x, steps[worst].y, steps[worst].z, gate);
			script.levelMin = gate;
		}
	}
	botlog::debug("[LEVEL_GATE] hunts: {} walk into a gated room, {} levelMin raised", gatedHunts, raised);
}

uint32_t BotEngine::levelGateRoomOf(const Position& p) const {
	if (levelGate_.gatedRooms == 0) {
		return 0;
	}
	return levelGate_.roomNear(p.x, p.y, p.z, zFloodPassableFast(p.x, p.y, p.z));
}

bool BotEngine::levelGateRefuses(const BotState& bot, const Position& target, const char* site, bool countSkip) {
	if (levelGate_.gatedRooms == 0 || bot.cachedLevel == 0) {
		return false;
	}
	const uint32_t toRoom = levelGateRoomOf(target);
	if (toRoom == 0 || levelGate_.reqOf(toRoom) <= bot.cachedLevel) {
		return false;
	}
	if (levelGateRoomOf(bot.currentPos) == toRoom) {
		return false; // already inside: moving around in there is fine
	}
	if (countSkip) {
		++s_levelGateSelSkips;
		const int64_t now = OTSYS_TIME();
		if (now - s_levelGateSelLogMs >= 30000) {
			s_levelGateSelLogMs = now;
			const auto& door = levelGate_.roomDoor[toRoom];
			botlog::debug("[LEVEL_GATE] skip {} bot='{}' level={} target=({},{},{}) room={} gate={} (door ({},{},{})) total={}", site,
				bot.name, bot.cachedLevel, target.x, target.y, target.z, toRoom, levelGate_.reqOf(toRoom), door.x, door.y, door.z,
				s_levelGateSelSkips);
		}
	}
	return true;
}

bool BotEngine::gateRefusedHop(uint32_t guid, const Position& portalPos, const Position& from) const {
	auto it = s_gateRefusedHops.find(guid);
	if (it == s_gateRefusedHops.end()) {
		return false;
	}
	const uint64_t key = botTileKey(portalPos);
	const int64_t now = OTSYS_TIME();
	for (const auto& h : it->second) {
		if (h.portalKey == key && h.expiry > now && h.from.z == from.z
		    && std::max(std::abs(static_cast<int32_t>(h.from.x) - static_cast<int32_t>(from.x)),
		                std::abs(static_cast<int32_t>(h.from.y) - static_cast<int32_t>(from.y))) <= DOOR_GATE_HOP_RADIUS) {
			return true;
		}
	}
	return false;
}

// #344 a: the gated door BFS proved `portalPos` unreachable from `from` for this bot (and reachable
// with every door open). Excluded for this bot by zPlanFullRoute until the TTL ends or the bot plans
// from somewhere else. Telemetry: one [DOOR_GATE] refused-hop line per 30 s with the running totals;
// repeatHops (a leg built again to an excluded hop) must stay 0.
void BotEngine::noteGateRefusedHop(BotState& bot, const Position& portalPos, const Position& from, const char* site) {
	auto& list = s_gateRefusedHops[bot.guid];
	const int64_t now = OTSYS_TIME();
	std::erase_if(list, [now](const GateRefusedHop& h) { return h.expiry <= now; });
	const uint64_t key = botTileKey(portalPos);
	std::erase_if(list, [key](const GateRefusedHop& h) { return h.portalKey == key; });
	list.push_back(GateRefusedHop { key, from, now + DOOR_GATE_HOP_TTL_MS });
	++s_doorGateHopRefused;
	castLog(bot, fmt::format("ZLEG: [DOOR_GATE] hop ({},{},{}) is behind a door level {} cannot pass -- excluded, replanning",
		portalPos.x, portalPos.y, portalPos.z, bot.cachedLevel));
	if (now - s_doorGateHopLogMs >= 30000) {
		s_doorGateHopLogMs = now;
		botlog::debug("[DOOR_GATE] refused hop bot='{}' level={} portal=({},{},{}) from=({},{},{}) site={} hops={} repeatHops={} "
			"targets={} portalExcl={} selSkips={}",
			bot.name, bot.cachedLevel, portalPos.x, portalPos.y, portalPos.z, from.x, from.y, from.z, site, s_doorGateHopRefused,
			s_doorGateRepeatHops, s_doorGateTargetRefused, s_doorGatePortalExcl, s_levelGateSelSkips);
	}
}

// ============================================================================
// Graph build
// ============================================================================

namespace {

// ---- Portal-graph disk cache --------------------------------------------------------------
//
// Rebuilding the graph costs ~21s (ZGRAPH ~3s + ZCOMP ~18s flood-filling 4M cells) and runs
// SYNCHRONOUSLY on the single dispatcher thread, so every /cavebot reload froze the whole server
// for ~22s — long enough for clients to time out and report "connection failed", which is
// indistinguishable from a crash. The graph is a pure function of the MAP, which does not change
// on reload, so persist it and reload it instead.
//
// Keyed on the map file's size+mtime: replacing the .otbm invalidates the cache automatically.
// If the map cannot be stat'd we neither read nor write a cache and simply rebuild — a stale
// graph would mis-route every bot, so "cannot verify" must mean "rebuild", never "assume valid".
constexpr uint32_t ZCACHE_MAGIC = 0x5A474331; // 'ZGC1'
// v2 appends the fishing-spot index (BOT_SUPPLY_REALISM). v3 dropped isolated islets; v4 adds
// the per-floor component reachability filter. v9 harvests fishing water via zCellIsClearWater
// instead of the raw ground-id test, so a ship — an item stacked ON water ground — is excluded at
// harvest instead of only in the live scan; every cache through v8 was built before that
// predicate existed and still hands out ship tiles on load. Bumping the version is what makes an
// existing cache rebuild rather than be read back with a stale/absent section.
//
// v10 appends the house-interior index (BOT_HOUSE_VISIT) and excludes water inside houses from the
// fishing harvest. Note the constant lives in this .so TU, so the one-off rebuild it forces fires
// on the first `/cavebot reload` after the deploy as well as on the restart — and that rebuild is
// SYNCHRONOUS on the dispatcher thread, i.e. a deliberate ~21s freeze of the whole server, not a
// deadlock. Expect fishing-spot counts to drop slightly on that rebuild: that is the house-water
// exclusion, not a regression.
// v11 stops the flood walking through WINDOWS. zFloodPassableAt's door escape keyed on
// ItemType::isDoor(), and Tibia types many solid, permanently-shut things as doors — a stone
// window (6445) is `type="door"` in items.xml. Because the SAME predicate builds the per-floor
// component labels below, windows have been silently merging components map-wide, which is why
// the planner could believe in same-floor routes that A* refuses and in floor hops that lead
// nowhere. Every cached graph through v10 was built with that flaw baked into its components, so
// the version must move or the fix would be invisible on any machine with a warm cache.
// v12 (#137) appends the static flood-passability bitmap (botnav::ZPassBitmap): one bit per cell with
// zFloodPassableAt's answer at build time, read by the planner floods and the component pass. A v11
// cache has no such section, so it must rebuild once -- the ~21 s synchronous freeze, now shorter
// because the component pass runs on the bitmap.
// v13 (#138) appends the whole-map component labels (botnav::ZCompLabels) after the bitmap, keyed by
// the bitmap's canonical block ids (v12's block order was sweep order, hence the bump).
// v14 (#139 D-real) appends the walk steps of every plain adjacency entry, keyed by the adjacency's
// own hash so a changed adjacency recomputes them instead of misreading them.
// v15 (#225): the flood predicate's cached-tile branch no longer counts blockPathFind items as walls
// (the live-tile branch never did). Bitmap, components, oracle and step tables all change with it.
// v16 (#225): ... and it recognises a teleport by its item TYPE, as Item::getTeleport() does, not only by
// a stored destination (dest-less magic forcefields were passable in the cached branch only).
// v17 (#298): a stone pile stacked on the floor (867 on sand) is a SHOVEL_HOLE portal too; it was only
// recognised as ground. Portals, adjacency, oracle and step tables all change with it.
// v18 (#341): key-LOCKED doors are flood-passable (key_door.lua opens them for bots), so the bitmap
// gains their cells and components / oracle / step tables merge through them.
// v19 (#344): a trailing section of the level doors (position + required level) the sweep found, so the
// level-gate index can be rebuilt on a cache load.
// v20 (#344): an aid-0 LEVEL door is not flood-passable (level_door.lua refuses every player): the bitmap
// loses those cells and components / oracle / step tables stop merging through them.
// v21 (#346): an aid-0 QUEST door with no unique id is not flood-passable either (quest_door.lua needs an
// aid for everybody); a door's aid falls back to the startup tables (door_quest.lua / door_level.lua),
// whose FNV key now sits in the header after the map mtime: editing a table rebuilds the cache.
// v22 (#346): a trailing section with the level-gate index itself (rooms, cell -> room, portal -> room)
// under the hash of its inputs, so a warm boot adopts it instead of re-running its floods (~1.1 s).
// v23 (#354): after the startup-table key, the door stamps (every quest / level door cell with the raw aid
// and uid the sweep read); a load re-reads those cells and rebuilds when one differs.
// v24 (#410): a cell whose only solid things are pushable items (movable, no uid, not IMMOVABLE_ACTION_ID,
// not in a house) is flood-passable, so the bitmap gains those cells and components / oracle / step
// tables merge through them (hunt 1282's statue at (32637,31907,3)).
// v25 (#443): the scripted stone pile 1822 at (33222,31100,7) is a SHOVEL_HOLE portal landing at
// (33223,31100,8) (onUseShovel's teleport; botnav::kShovelScriptedPiles). Portals and the tables keyed
// on them change with it.
// v26: a quest script's aid on a level-door item (the Seven Keys doors, aid 23101 on 30033-30036) is a
// QUEST door (botnav::isQuestAidOnLevelDoor), so those cells leave the level-door section and the
// level-gate index stops gating the Dream Courts z13 winter / z14 east / z15 rooms.
// v27 (#24): on a core that decays map items on load (Crystal), an immovable floor-change item with a
// duration is classified as what it settles into (zSettledMapId): decayed holes are no HOLE portal.
// v28 (#24): the same for tiles already loaded at build time (spawns load them before the hole closes).
// v29 (#35, removed): frozen map ice holes (610 -> 6683) were PICK_HOLE portals, opened with a pick.
// v30 (#60): 610 is permanent again (#57, items.xml): a map ice hole is a plain HOLE portal (walk in, fall).
constexpr uint32_t ZCACHE_VERSION = 30;

std::string zCachePath() {
	return "libbot_engine.zgraph.cache";
}

// size+mtime of the loaded map, or false when it cannot be determined.
bool zMapFingerprint(int64_t& outSize, int64_t& outMtime) {
	const std::string mapName = g_configManager().getString(MAP_NAME);
	if (mapName.empty()) {
		return false;
	}
	const std::string dataDir = g_configManager().getString(DATA_DIRECTORY);
	// The core composes the map path the same way (Game::loadMap: dataPackDirectory/world/<mapName>.otbm).
	// No hard-coded datapack name: the datapack directory comes from the core config only.
	const std::vector<std::string> candidates = {
		dataDir + "/world/" + mapName + ".otbm",
		mapName + ".otbm",
	};
	for (const auto& p : candidates) {
		std::error_code ec;
		const auto sz = std::filesystem::file_size(p, ec);
		if (ec) {
			continue;
		}
		const auto mt = std::filesystem::last_write_time(p, ec);
		if (ec) {
			continue;
		}
		outSize = static_cast<int64_t>(sz);
		outMtime = static_cast<int64_t>(mt.time_since_epoch().count());
		return true;
	}
	return false;
}

template <class T>
void zcWrite(std::ofstream& o, const T& v) {
	o.write(reinterpret_cast<const char*>(&v), sizeof(T));
}
template <class T>
bool zcRead(std::ifstream& i, T& v) {
	return static_cast<bool>(i.read(reinterpret_cast<char*>(&v), sizeof(T)));
}

// #354 item 1: the door aids the cache depends on, read back from the map on a warm boot. The header key
// covers the startup tables, but any other script may stamp an aid / uid on a door before the sweep (the
// list of tables map_attributes_loader.lua loads is itself outside the key), and the sweep reads the
// LIVE aid. So the sweep records every quest / level door cell with the raw aid and uid it read, the
// cache keeps that list (v23), and a load re-reads the same cells (~600, no materialising) and rebuilds
// on any difference. Raw values, not the table fallback: the tables have their own key. The door may be
// open on a load during a reload, so the reader accepts the open id too and maps it to its closed id.
struct ZDoorStamp {
	uint16_t x = 0, y = 0;
	uint8_t z = 0, kind = 0; // kind: BotDoorKind of the closed id
	uint16_t aid = 0, uid = 0;
};
std::vector<ZDoorStamp> g_zDoorStamps; // the sweep's list (or the loaded one), written by saveZGraphCache

// The first door-table item on the cell (closed or open id), raw aid / uid. False = no door here.
bool zDoorStampAt(int32_t x, int32_t y, int32_t z, ZDoorStamp& out) {
	static const std::unordered_map<uint16_t, uint16_t> openToClosed = [] {
		std::unordered_map<uint16_t, uint16_t> m;
		for (const auto& [closedId, openId] : BotEngine::getDoorTable()) {
			m.emplace(openId, closedId);
		}
		return m;
	}();
	auto closedOf = [](uint16_t id) -> uint16_t {
		if (BotEngine::getDoorTable().count(id)) {
			return id;
		}
		const auto it = openToClosed.find(id);
		return it == openToClosed.end() ? 0 : it->second;
	};
	out = ZDoorStamp { static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z), 0, 0, 0 };
	const ZCell c = zCellAt(x, y, z);
	if (c.tile) {
		if (const auto* items = c.tile->getItemList()) {
			for (const auto& item : *items) {
				if (const uint16_t closed = closedOf(item->getID())) {
					out.kind = static_cast<uint8_t>(BotEngine::doorKind(closed));
					out.aid = item->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID);
					out.uid = item->getAttribute<uint16_t>(ItemAttribute_t::UNIQUEID);
					return true;
				}
			}
		}
		return false;
	}
	if (c.cached) {
		for (const auto& it : c.cached->items) {
			if (const uint16_t closed = closedOf(it->id)) {
				out.kind = static_cast<uint8_t>(BotEngine::doorKind(closed));
				out.aid = it->actionId;
				out.uid = it->uniqueId;
				return true;
			}
		}
	}
	return false;
}

// #346 item 1: the level-gate index section. `built` = 0 writes an empty marker (no index: no level doors).
void zcWriteLevelGate(std::ofstream& o, const botnav::LevelGateIndex& g, uint64_t key) {
	zcWrite(o, key);
	zcWrite(o, static_cast<uint8_t>(g.built ? 1 : 0));
	if (!g.built) {
		return;
	}
	for (const uint32_t v : { g.doors, g.floods, g.worldSides, g.seededWorld, g.regions, g.gatedRooms, g.unreachedRegions, g.links }) {
		zcWrite(o, v);
	}
	zcWrite(o, g.visited);
	zcWrite(o, static_cast<uint32_t>(g.roomReq.size()));
	for (size_t r = 0; r < g.roomReq.size(); ++r) {
		zcWrite(o, g.roomReq[r]);
		zcWrite(o, r < g.roomCells.size() ? g.roomCells[r] : 0u);
		const botnav::LevelDoor d = r < g.roomDoor.size() ? g.roomDoor[r] : botnav::LevelDoor {};
		zcWrite(o, d.x);
		zcWrite(o, d.y);
		zcWrite(o, d.z);
		zcWrite(o, d.req);
	}
	for (const auto* m : { &g.cellRoom, &g.portalRoom }) {
		zcWrite(o, static_cast<uint32_t>(m->size()));
		for (const auto& [k, room] : *m) {
			zcWrite(o, k);
			zcWrite(o, room);
		}
	}
}

bool zcReadLevelGate(std::ifstream& in, botnav::LevelGateIndex& g, uint64_t& key) {
	uint8_t present = 0;
	if (!zcRead(in, key) || !zcRead(in, present)) {
		return false;
	}
	if (!present) {
		return true; // nothing cached; g stays !built
	}
	for (uint32_t* v : { &g.doors, &g.floods, &g.worldSides, &g.seededWorld, &g.regions, &g.gatedRooms, &g.unreachedRegions, &g.links }) {
		if (!zcRead(in, *v)) {
			return false;
		}
	}
	uint32_t nRooms = 0;
	if (!zcRead(in, g.visited) || !zcRead(in, nRooms) || nRooms == 0 || nRooms > 100000 || nRooms != g.gatedRooms + 1) {
		return false;
	}
	g.roomReq.assign(nRooms, 0);
	g.roomCells.assign(nRooms, 0);
	g.roomDoor.assign(nRooms, botnav::LevelDoor {});
	for (uint32_t r = 0; r < nRooms; ++r) {
		auto& d = g.roomDoor[r];
		if (!zcRead(in, g.roomReq[r]) || !zcRead(in, g.roomCells[r]) || !zcRead(in, d.x) || !zcRead(in, d.y) || !zcRead(in, d.z)
		    || !zcRead(in, d.req)) {
			return false;
		}
	}
	for (auto* m : { &g.cellRoom, &g.portalRoom }) {
		uint32_t n = 0;
		if (!zcRead(in, n) || n > 50000000) {
			return false;
		}
		m->reserve(n);
		for (uint32_t i = 0; i < n; ++i) {
			uint64_t k = 0;
			uint32_t room = 0;
			if (!zcRead(in, k) || !zcRead(in, room) || room == 0 || room >= nRooms) {
				return false;
			}
			m->emplace(k, room);
		}
	}
	g.built = true;
	return true;
}

} // namespace

// BOT_SUPPLY_REALISM: turn raw water cells into per-town fishing spots.
//
// A "spot" is a water tile plus a walkable, non-floor-change tile to stand on with clear line
// of sight to it — everything the fishing action needs (`fishing:allowFarUse(true)` permits
// <7,5> with LOS on the same floor, and we stand 1 tile away).
//
// Order matters for cost: GRID-THIN FIRST, then resolve stand tiles and assign towns. Town
// assignment is an O(towns) temple-distance scan per candidate and there are ~2M water cells,
// so doing it before thinning would be ~60M distance computations for an index we cap at
// botFishMaxSpotsPerTown entries per town.
void BotEngine::buildFishingSpotIndex(const std::vector<Position>& waterCells) {
	const int64_t t0 = botMonoMs();
	fishingSpots_.clear();
	zFishDropped_ = 0;
	if (waterCells.empty()) {
		return;
	}

	const int32_t perTownCap = std::max(1, static_cast<int32_t>(livenessCfg_.fishMaxSpotsPerTown));
	uint32_t noStandTile = 0, noTown = 0, islet = 0;

	// Reject stand tiles on isolated islets and ledges.
	//
	// zWalkableAt proves a tile is STANDABLE, not REACHABLE, and shoreline is exactly where the
	// two diverge — a sandbar or a ledge across the water is perfectly walkable and completely
	// cut off. Found in live testing: a bot sent to (33156,31903,7) near Edron walked to within
	// 39 tiles, then reported "started" with an empty walk queue every tick until the 4-minute
	// walk budget expired. `/cavebot route` confirmed *** NO PATH ***.
	//
	// A bounded flood is the cheap test: anything connected to real terrain reaches the cap
	// almost immediately, while an islet exhausts its own tiles first. This is not full
	// connectivity (a large disconnected island would still pass), but it removes the class of
	// failure that actually occurs, and the per-spot cost is trivial because the flood aborts
	// the moment it hits the cap.
	constexpr int32_t ISLET_MIN_TILES = 80;
	std::unordered_set<uint64_t> seen;
	std::vector<std::pair<int32_t, int32_t>> stack;
	auto standsOnRealTerrain = [&](const Position& p) {
		seen.clear();
		stack.clear();
		stack.push_back({ static_cast<int32_t>(p.x), static_cast<int32_t>(p.y) });
		seen.insert((static_cast<uint64_t>(p.x) << 20) | static_cast<uint64_t>(p.y));
		int32_t count = 0;
		while (!stack.empty() && count < ISLET_MIN_TILES) {
			auto [cx, cy] = stack.back();
			stack.pop_back();
			++count;
			for (int32_t dx = -1; dx <= 1; ++dx) {
				for (int32_t dy = -1; dy <= 1; ++dy) {
					if (dx == 0 && dy == 0) {
						continue;
					}
					const int32_t nx = cx + dx, ny = cy + dy;
					const uint64_t k = (static_cast<uint64_t>(nx) << 20) | static_cast<uint64_t>(ny);
					if (seen.count(k) || !zFloodPassableFast(nx, ny, p.z)) {
						continue;
					}
					seen.insert(k);
					stack.push_back({ nx, ny });
				}
			}
		}
		return count >= ISLET_MIN_TILES;
	};

	// VALIDATE EVERY CANDIDATE, THEN THIN. Doing it the other way round is what reduced Venore --
	// a canal city with water beside the depot -- to a single spot: one arbitrary representative
	// per 12x12 cell was chosen first, and in a canal that representative is usually the tile
	// whose only non-water neighbour is a building wall, so the whole cell died on the walkability
	// probe even though a street-side tile existed a few squares away. Validating first and
	// thinning the survivors keeps one GOOD spot per cell instead of gambling on one arbitrary
	// one. The sweep's shoreline pre-filter already cut the input from ~2M to ~135k, so the extra
	// probes are affordable.
	struct Cand { Position water, stand; };
	std::vector<Cand> valid;
	valid.reserve(waterCells.size() / 8 + 16);
	for (const auto& w : waterCells) {
		// A walkable neighbour to stand on. Cardinals first (a straight cast reads better than a
		// diagonal one), then diagonals.
		static const int32_t kDx[8] = { 0, 0, -1, 1, -1, 1, -1, 1 };
		static const int32_t kDy[8] = { -1, 1, 0, 0, -1, -1, 1, 1 };
		Position stand;
		bool found = false;
		for (int n = 0; n < 8 && !found; ++n) {
			const int32_t nx = static_cast<int32_t>(w.x) + kDx[n];
			const int32_t ny = static_cast<int32_t>(w.y) + kDy[n];
			if (!zWalkableAt(nx, ny, w.z)) {
				continue;
			}
			const Position cand(static_cast<uint16_t>(nx), static_cast<uint16_t>(ny), w.z);
			// zWalkableAt already rejects floor-change and teleport tiles, which is what keeps a
			// bot from parking on stairs to fish.
			if (!g_game().map.isSightClear(cand, w, true)) {
				continue;
			}
			stand = cand;
			found = true;
		}
		if (!found) {
			noStandTile++;
			continue;
		}
		valid.push_back({ w, stand });
	}

	// Thin the VALIDATED set so spots spread along a shore instead of clustering.
	constexpr int32_t GRID = 12;
	std::unordered_set<uint64_t> gridSeen;
	std::vector<Cand> thinned;
	thinned.reserve(valid.size() / 4 + 16);
	for (const auto& c : valid) {
		const uint64_t gk = (static_cast<uint64_t>(c.water.x / GRID) << 40)
			| (static_cast<uint64_t>(c.water.y / GRID) << 8) | static_cast<uint64_t>(c.water.z);
		if (!gridSeen.insert(gk).second) {
			continue;
		}
		thinned.push_back(c);
	}

	// Randomize before the per-town cap is applied. `thinned` is still in SECTOR SWEEP ORDER
	// (raster over sx, then sy) — a town with water on several sides (Thais: canal plus open sea)
	// would otherwise have its cap filled entirely by whichever side the sweep reaches first,
	// leaving the rest of that town's shoreline unindexed. One-time reload-time cost on an
	// already-thinned set, so a full shuffle is cheap; same idiom as bot_combat.cpp's candidate
	// shuffle.
	{
		auto rng = std::mt19937(std::random_device{}());
		std::shuffle(thinned.begin(), thinned.end(), rng);
	}

	for (const auto& cand : thinned) {
		const Position& w = cand.water;
		const Position& stand = cand.stand;
		if (!standsOnRealTerrain(stand)) {
			islet++;
			continue;
		}

		// Nearest temple wins the spot, same idiom buildNpcApproachAnchors uses. The z term is
		// weighted so a shore directly below a town does not get stolen by a closer-in-xy town
		// on another floor.
		uint32_t bestTown = 0;
		int32_t bestDist = INT32_MAX;
		for (const auto& [townId, town] : g_game().map.towns.getTowns()) {
			if (!town) {
				continue;
			}
			const auto tpos = town->getTemplePosition();
			const int32_t d = std::abs(static_cast<int32_t>(w.x) - static_cast<int32_t>(tpos.x))
				+ std::abs(static_cast<int32_t>(w.y) - static_cast<int32_t>(tpos.y))
				+ std::abs(static_cast<int32_t>(w.z) - static_cast<int32_t>(tpos.z)) * 10;
			if (d < bestDist) {
				bestDist = d;
				bestTown = townId;
			}
		}
		if (bestTown == 0) {
			noTown++;
			continue;
		}
		// Nearest-temple assignment alone lets a shore 300+ tiles out still "belong" to a town
		// (Carlin was collecting spots up near 31446, ~340 tiles from its temple). Those can
		// never be selected — botFishMaxDist is 150 — but they would consume the per-town cap
		// and crowd out the usable ones. Bound the index generously above that limit.
		constexpr int32_t MAX_SPOT_DIST_FROM_TOWN = 250;
		if (auto town = g_game().map.towns.getTown(bestTown)) {
			const auto tpos = town->getTemplePosition();
			const int32_t cheb = std::max(
				std::abs(static_cast<int32_t>(w.x) - static_cast<int32_t>(tpos.x)),
				std::abs(static_cast<int32_t>(w.y) - static_cast<int32_t>(tpos.y)));
			if (cheb > MAX_SPOT_DIST_FROM_TOWN) {
				noTown++;
				continue;
			}
		}
		auto& list = fishingSpots_[bestTown];
		if (static_cast<int32_t>(list.size()) >= perTownCap) {
			continue;
		}
		list.push_back(FishingSpot { w, stand, bestTown });
	}

	uint32_t total = 0;
	for (const auto& [t, v] : fishingSpots_) {
		total += static_cast<uint32_t>(v.size());
	}
	botlog::debug("[BotFish] indexed {} spots across {} towns (water cells={} "
	                "validated={} thinned={} noStandTile={} islet={} noTown={}) in {} ms",
	                total, fishingSpots_.size(), waterCells.size(), valid.size(), thinned.size(),
	                noStandTile, islet, noTown, botMonoMs() - t0);
}

// BOT_HOUSE_VISIT: bucket the sweep's raw house cells into houseInteriors_, keyed house -> floor.
//
// Kept deliberately dumb: no thinning, no reachability filtering, no town assignment. Unlike
// fishing spots — where a 2M-cell water set has to be reduced before the expensive per-candidate
// probes — a house interior is already tiny (~100-200 tiles), the whole point is to keep ALL of
// its idle tiles so the pick can be random, and every tile is by construction inside one small
// enclosed space. Everything selective happens later, per visit, in bot_house.cpp.
//
// townId and entry are filled in here from the live House object rather than the sweep: they are
// per-house facts, not per-tile ones, and Houses::getHouses() is a few hundred entries.
void BotEngine::buildHouseInteriorIndex(const std::vector<HouseCell>& cells) {
	const int64_t t0 = botMonoMs();
	houseInteriors_.clear();
	if (cells.empty()) {
		return;
	}

	for (const auto& hc : cells) {
		auto& interior = houseInteriors_[hc.houseId];
		auto& floor = interior.floors[hc.pos.z];
		if (hc.dummy) {
			floor.dummyTiles.push_back(hc.pos);
		} else if (hc.locker) {
			floor.lockerTiles.push_back(hc.pos);
		} else if (hc.walkable) {
			floor.idleTiles.push_back(hc.pos);
		}
	}

	uint32_t idle = 0, dummies = 0, lockers = 0;
	for (auto& [houseId, interior] : houseInteriors_) {
		if (const auto& house = g_game().map.houses.getHouse(houseId)) {
			interior.townId = house->getTownId();
			interior.entry = house->getEntryPosition();
		}
		for (const auto& [z, floor] : interior.floors) {
			idle += static_cast<uint32_t>(floor.idleTiles.size());
			dummies += static_cast<uint32_t>(floor.dummyTiles.size());
			lockers += static_cast<uint32_t>(floor.lockerTiles.size());
		}
	}

	botlog::debug("[HOUSE_INDEX] {} houses (cells={} idle={} dummies={} lockers={}) in {} ms",
	                houseInteriors_.size(), cells.size(), idle, dummies, lockers, botMonoMs() - t0);
}

// BOT_SUPPLY_REALISM: find the genuinely nearest CASTABLE water for a bot standing at `from`, and
// get it as close to the shoreline as walkability allows.
//
// Stand and cast tile are independent. fishing.lua's allowFarUse(true) lets Actions::canUseFar
// cast up to FISH_CAST_RANGE_X/Y tiles away with clear LOS (actions.cpp:211) — a bot does not have
// to touch the water to fish it, any more than a player standing on a dock does. So this ring-scans
// WALKABLE STAND CANDIDATES outward from the bot, starting at radius 0 (the bot's own tile), and
// for each ring of candidates — nearest first — collects every clear water tile inside ITS throw
// box via botfish::findNearestStand. That EXISTENCE search stops at the first candidate that has any
// water — the ring radius r at which it stops is a hard cap on how far the bot ever walks to reach
// water AT ALL, which is what keeps this from wandering past close water toward something further
// out. That half of the design is UNCHANGED from the previous round.
//
// What changed: it used to also SETTLE for that first candidate, cast and all. r=0 is the bot's own
// tile, and if water happened to sit at the far edge of its throw box (7 tiles out) the bot fished
// from exactly where it was already standing — even with a tile 1 step from the water sitting right
// there. Now, once existence is proven at ring r0, zClosestStandForWater re-centres the search on
// the actual water tile found and ring-expands OUTWARD FROM THE WATER (bounded to its own <=7,5
// throw box — nothing further out could ever cast here, so this second pass is bounded regardless
// of maxRadius) for the walkable tile genuinely closest to it. That candidate is always at least as
// good as r0's own stand: r0's stand is itself a legal answer to the second search too (it is how
// `water` was found to begin with), so a LOS-budget cut-off or a shore with nothing closer degrades
// to exactly the old single-phase result, never worse.
//
// The invariant from the previous round — "a bot that already has castable water in range never
// walks PAST it toward water further away" — still holds exactly as before: the outward, bot-
// centred search still stops at the first ring with any hit, so a bot 140 tiles from anything still
// searches at most maxRadius rings and returns false, same as always. What is gone is the WEAKER
// invariant that a bot with water already in range never moves AT ALL — that one only ever held
// because the two searches used to be the same search. They are cleanly separable: "how far do I
// walk to reach water" (still bot-centred, still stops at the first hit — unbounded distances stay
// impossible) and "how close do I get to it once I'm there" (now water-centred, always <=7 tiles,
// run once per call, so the far case pays nothing extra for it).
//
// Ordering, spelled out: WATER FIRST, then MINIMISE THE STAND. Phase one's job is only to prove
// water is reachable at all and hand back ONE concrete tile to aim at — the water closest to the
// winning stand, by Chebyshev distance, out of everything in that stand's throw box. Phase two then
// finds the best stand for THAT tile. Enumerating every (stand, water) pair in the search area and
// ranking the lot was considered and rejected: it would pay for a full <=7,5 LOS scan from every
// ring candidate instead of stopping at the first, which is exactly the unbounded cost
// FISH_LOS_PROBE_BUDGET exists to prevent.
//
// The cast target is `water` itself now, not a uniform-random pick among the final stand's whole
// throw box: once the stand is chosen specifically to be close to that tile, casting somewhere else
// in its box would undo the point of choosing it. Diversity across bots still comes from the map —
// different bots standing at different positions find different nearest water — so this needs no
// randomisation of its own.
//
// SAME FLOOR ONLY, by construction: `from.z` is used throughout and never varies within one call.
// selectFishingSpot (bot_supply.cpp) is what tries neighbouring floors, by calling this function
// again with a z-shifted `from` — see that function's own header for why the cross-floor retry
// belongs in the caller, in strict priority order below the same-floor index, and not in here.
//
// The prebuilt index cannot answer either half of this: it grid-thins at 12x12, caps each town's
// spots in raw sweep order, and resolves "stand" as a tile ADJACENT to the water only, so a shore
// with no walkable tile touching the water at all (a raised bank, a rocky edge) has nothing
// indexed. The index stays useful as a coarse "this town has water, walk roughly there" hint for
// bots this function finds nothing for at all (selectFishingSpot's fallback).
bool BotEngine::findNearbyFishingSpot(const Position& from, int32_t maxRadius, FishingSpot& out) const {
	int32_t losBudget = FISH_LOS_PROBE_BUDGET;
	return findNearbyFishingSpot(from, maxRadius, out, losBudget);
}

// Shares `losBudget` with the caller instead of owning a fresh one — see the declaration in
// bot_engine_impl.hpp for why the portal-anchored cross-floor phase needs that. Identical
// algorithm to the 3-arg overload; only the budget's origin differs, so the commentary on the
// search itself lives on the header above rather than being duplicated here.
bool BotEngine::findNearbyFishingSpot(const Position& from, int32_t maxRadius, FishingSpot& out,
                                      int32_t& losBudget) const {
	// Clear water is castable from anywhere in FISH_CAST_RANGE_X/Y with a clear line of sight, not only from the
	// tile beside it: that is what lets a bot fish from where it already stands, like a player casting from a dock.
	// The area is read once (bot_fishcore.hpp); only the sight checks cost more than a map read, hence losBudget.
	const botfish::ClearWaterMap clearWater({ from.x, from.y }, maxRadius + FISH_CAST_RANGE_X, maxRadius + FISH_CAST_RANGE_Y,
		[&from](int32_t x, int32_t y) { return zCellIsClearWaterAt(x, y, from.z); });
	const auto at = [&from](const botfish::Cell& tile) {
		return Position(static_cast<uint16_t>(tile.x), static_cast<uint16_t>(tile.y), from.z);
	};

	botfish::Cell found;
	std::vector<botfish::Cell> castable;
	if (!botfish::findNearestStand({ from.x, from.y }, maxRadius, { FISH_CAST_RANGE_X, FISH_CAST_RANGE_Y }, clearWater,
			[&from](int32_t x, int32_t y) { return zWalkableAt(x, y, from.z); },
			[&at](const botfish::Cell& stand, const botfish::Cell& water) { return g_game().map.isSightClear(at(stand), at(water), true); },
			losBudget, found, castable)) {
		return false; // no water, or the sight budget is spent: the index fallback (selectFishingSpot) picks this up
	}

	// Existence proven. Anchor phase two on the water tile CLOSEST TO THIS STAND (not necessarily closest to `from`:
	// the two coincide almost always, since the stand is itself the candidate nearest to `from`, but anchoring on the
	// stand's own distance is what keeps phase two's improvement monotonic; see zClosestStandForWater's contract).
	const Position stand = at(found);
	Position water = at(castable.front());
	for (const auto& tile : castable) {
		if (botnav::zCheb(stand, at(tile)) < botnav::zCheb(stand, water)) {
			water = at(tile);
		}
	}
	out.stand = zClosestStandForWater(water, stand, losBudget);
	out.water = water;
	out.townId = 0; // local find — the town is whatever the bot is standing in
	return true;
}

bool BotEngine::loadZGraphCache() {
	int64_t mapSize = 0, mapMtime = 0;
	if (!zMapFingerprint(mapSize, mapMtime)) {
		return false;
	}
	std::ifstream in(zCachePath(), std::ios::binary);
	if (!in) {
		return false;
	}
	uint32_t magic = 0, version = 0;
	int64_t cachedSize = 0, cachedMtime = 0;
	if (!zcRead(in, magic) || !zcRead(in, version) || !zcRead(in, cachedSize) || !zcRead(in, cachedMtime)) {
		return false;
	}
	if (magic != ZCACHE_MAGIC || version != ZCACHE_VERSION
		|| cachedSize != mapSize || cachedMtime != mapMtime) {
		return false; // different map, or a format change — rebuild
	}
	uint64_t cachedDoorTables = 0; // v21 (#346)
	if (!zcRead(in, cachedDoorTables) || cachedDoorTables != zDoorTables().key) {
		botlog::debug("[ZGRAPH] cache built with other startup tables: rebuilding");
		return false;
	}
	{
		// v23 (#354 item 1): re-read the door cells the sweep saw; any aid / uid / door change rebuilds.
		const int64_t tStamps = botMonoMs();
		uint32_t nStamps = 0;
		if (!zcRead(in, nStamps) || nStamps > 200000) {
			return false;
		}
		std::vector<ZDoorStamp> stamps(nStamps);
		for (auto& s : stamps) {
			if (!zcRead(in, s.x) || !zcRead(in, s.y) || !zcRead(in, s.z) || !zcRead(in, s.kind) || !zcRead(in, s.aid)
				|| !zcRead(in, s.uid)) {
				return false;
			}
		}
		uint32_t changed = 0;
		ZDoorStamp firstOld, firstNow;
		for (const auto& s : stamps) {
			ZDoorStamp now;
			const bool door = zDoorStampAt(s.x, s.y, s.z, now);
			if (!door || now.kind != s.kind || now.aid != s.aid || now.uid != s.uid) {
				if (changed++ == 0) {
					firstOld = s;
					firstNow = now;
				}
			}
		}
		if (changed > 0) {
			botlog::debug("[ZGRAPH] door stamps changed: cells={} changed={} first=({},{},{}) aid {}->{} uid {}->{} kind {}->{} "
				"in {} ms: rebuilding",
				nStamps, changed, firstOld.x, firstOld.y, firstOld.z, firstOld.aid, firstNow.aid, firstOld.uid, firstNow.uid,
				firstOld.kind, firstNow.kind, botMonoMs() - tStamps);
			return false;
		}
		botlog::debug("[ZGRAPH] door stamps verified: cells={} changed=0 in {} ms", nStamps, botMonoMs() - tStamps);
		g_zDoorStamps = std::move(stamps); // kept for the re-save after a step / level-gate recompute
	}
	uint32_t nPortals = 0, nForced = 0, nComp = 0;
	if (!zcRead(in, nPortals)) {
		return false;
	}
	zGraph_.clear();
	for (uint32_t i = 0; i < nPortals; ++i) {
		botnav::ZPortal p;
		int32_t px = 0, py = 0, pz = 0, lx = 0, ly = 0, lz = 0;
		uint8_t kind = 0, down = 0, forced = 0;
		if (!zcRead(in, px) || !zcRead(in, py) || !zcRead(in, pz)
			|| !zcRead(in, lx) || !zcRead(in, ly) || !zcRead(in, lz)
			|| !zcRead(in, kind) || !zcRead(in, down) || !zcRead(in, forced)) {
			zGraph_.clear();
			return false;
		}
		p.pos = Position(static_cast<uint16_t>(px), static_cast<uint16_t>(py), static_cast<uint8_t>(pz));
		p.landing = Position(static_cast<uint16_t>(lx), static_cast<uint16_t>(ly), static_cast<uint8_t>(lz));
		p.kind = static_cast<botnav::ZPortalKind>(kind);
		p.goesDown = down != 0;
		p.landingForced = forced != 0;
		zGraph_.add(p);
	}
	zForcedLandings_.clear();
	if (!zcRead(in, nForced)) {
		zGraph_.clear();
		return false;
	}
	for (uint32_t i = 0; i < nForced; ++i) {
		uint64_t key = 0;
		if (!zcRead(in, key)) {
			zGraph_.clear();
			zForcedLandings_.clear();
			return false;
		}
		zForcedLandings_.insert(key);
	}
	zPortalComponent_.clear();
	if (!zcRead(in, nComp)) {
		zGraph_.clear();
		zForcedLandings_.clear();
		return false;
	}
	for (uint32_t i = 0; i < nComp; ++i) {
		uint64_t key = 0;
		uint32_t comp = 0;
		if (!zcRead(in, key) || !zcRead(in, comp)) {
			zGraph_.clear();
			zForcedLandings_.clear();
			zPortalComponent_.clear();
			return false;
		}
		zPortalComponent_[key] = comp;
	}
	// ---- v2: fishing-spot index ----
	// Same discipline as the sections above: any short read clears EVERY populated map and
	// returns false, so a truncated cache rebuilds from scratch rather than leaving the engine
	// half-loaded (a partial portal graph would mis-route every bot).
	fishingSpots_.clear();
	uint32_t nFishTowns = 0;
	auto bailFish = [&]() {
		zGraph_.clear();
		zForcedLandings_.clear();
		zPortalComponent_.clear();
		fishingSpots_.clear();
		return false;
	};
	if (!zcRead(in, nFishTowns)) {
		return bailFish();
	}
	for (uint32_t t = 0; t < nFishTowns; ++t) {
		uint32_t townId = 0, nSpots = 0;
		if (!zcRead(in, townId) || !zcRead(in, nSpots)) {
			return bailFish();
		}
		auto& list = fishingSpots_[townId];
		list.reserve(nSpots);
		for (uint32_t i = 0; i < nSpots; ++i) {
			int32_t wx = 0, wy = 0, wz = 0, sx = 0, sy = 0, sz = 0;
			if (!zcRead(in, wx) || !zcRead(in, wy) || !zcRead(in, wz)
				|| !zcRead(in, sx) || !zcRead(in, sy) || !zcRead(in, sz)) {
				return bailFish();
			}
			list.push_back(FishingSpot {
				Position(static_cast<uint16_t>(wx), static_cast<uint16_t>(wy), static_cast<uint8_t>(wz)),
				Position(static_cast<uint16_t>(sx), static_cast<uint16_t>(sy), static_cast<uint8_t>(sz)),
				townId });
		}
	}
	// ---- v10: house-interior index ----
	// Same all-or-nothing discipline; bailHouse clears the fishing section too.
	houseInteriors_.clear();
	auto bailHouse = [&]() {
		houseInteriors_.clear();
		return bailFish();
	};
	uint32_t nHouses = 0;
	if (!zcRead(in, nHouses)) {
		return bailHouse();
	}
	for (uint32_t h = 0; h < nHouses; ++h) {
		uint32_t houseId = 0, townId = 0, nFloors = 0;
		int32_t ex = 0, ey = 0, ez = 0;
		if (!zcRead(in, houseId) || !zcRead(in, townId)
			|| !zcRead(in, ex) || !zcRead(in, ey) || !zcRead(in, ez) || !zcRead(in, nFloors)) {
			return bailHouse();
		}
		auto& interior = houseInteriors_[houseId];
		interior.townId = townId;
		interior.entry = Position(static_cast<uint16_t>(ex), static_cast<uint16_t>(ey),
		                          static_cast<uint8_t>(ez));
		for (uint32_t f = 0; f < nFloors; ++f) {
			uint8_t z = 0;
			if (!zcRead(in, z)) {
				return bailHouse();
			}
			auto& floor = interior.floors[z];
			// idle, dummy, locker — same order as the writer.
			std::vector<Position>* lists[3] = { &floor.idleTiles, &floor.dummyTiles, &floor.lockerTiles };
			for (auto* list : lists) {
				uint32_t n = 0;
				if (!zcRead(in, n)) {
					return bailHouse();
				}
				list->reserve(n);
				for (uint32_t i = 0; i < n; ++i) {
					int32_t px = 0, py = 0;
					if (!zcRead(in, px) || !zcRead(in, py)) {
						return bailHouse();
					}
					list->push_back(Position(static_cast<uint16_t>(px), static_cast<uint16_t>(py), z));
				}
			}
		}
	}

	// ---- v12 (#137): flood-passability bitmap ----
	// Same all-or-nothing discipline: a short read clears everything and rebuilds.
	{
		auto bailPass = [&]() {
			zPass_.clear();
			return bailHouse();
		};
		uint32_t nBlocks = 0;
		if (!zcRead(in, nBlocks)) {
			return bailPass();
		}
		zPass_.raw.reserve(nBlocks);
		for (uint32_t b = 0; b < nBlocks; ++b) {
			int32_t bsx = 0, bsy = 0;
			uint8_t bz = 0;
			uint64_t w[4] = { 0, 0, 0, 0 };
			if (!zcRead(in, bsx) || !zcRead(in, bsy) || !zcRead(in, bz) || !zcRead(in, w[0]) || !zcRead(in, w[1])
				|| !zcRead(in, w[2]) || !zcRead(in, w[3])) {
				return bailPass();
			}
			zPass_.addRaw(bsx, bsy, bz, w);
		}
		zPass_.finalize();
		if (zPass_.blockCount() != nBlocks) {
			return bailPass();
		}
		// ---- v13 (#138): component labels, by canonical block id ----
		auto bailLab = [&]() {
			zLab_.clear();
			return bailPass();
		};
		uint32_t nComps = 0, nLab = 0, nPool = 0;
		if (!zcRead(in, nComps) || !zcRead(in, nLab) || nLab != nBlocks) {
			return bailLab();
		}
		zLab_.blockLab.resize(nLab);
		if (nLab && !in.read(reinterpret_cast<char*>(zLab_.blockLab.data()), static_cast<std::streamsize>(nLab) * sizeof(uint32_t))) {
			return bailLab();
		}
		if (!zcRead(in, nPool) || nPool % 256 != 0) {
			return bailLab();
		}
		zLab_.pool.resize(nPool);
		if (nPool && !in.read(reinterpret_cast<char*>(zLab_.pool.data()), static_cast<std::streamsize>(nPool) * sizeof(uint32_t))) {
			return bailLab();
		}
		zLab_.components = nComps;
		zLab_.mixedBlocks = nPool / 256;
		// ---- v14 (#139): adjacency walk steps (staged; buildZAdjacency checks the key) ----
		uint32_t nSteps = 0;
		if (!zcRead(in, zAdjStepsCachedKey_) || !zcRead(in, nSteps)) {
			return bailLab();
		}
		zAdjStepsCached_.resize(nSteps);
		if (nSteps && !in.read(reinterpret_cast<char*>(zAdjStepsCached_.data()), static_cast<std::streamsize>(nSteps) * sizeof(uint16_t))) {
			zAdjStepsCached_.clear();
			return bailLab();
		}
		// ---- v19 (#344): the level doors the sweep collected (the level-gate index is rebuilt from them) ----
		uint32_t nLevelDoors = 0;
		if (!zcRead(in, nLevelDoors) || nLevelDoors > 100000) {
			zAdjStepsCached_.clear();
			return bailLab();
		}
		zLevelDoors_.clear();
		zLevelDoors_.reserve(nLevelDoors);
		for (uint32_t i = 0; i < nLevelDoors; ++i) {
			botnav::LevelDoor d;
			if (!zcRead(in, d.x) || !zcRead(in, d.y) || !zcRead(in, d.z) || !zcRead(in, d.req)) {
				zLevelDoors_.clear();
				zAdjStepsCached_.clear();
				return bailLab();
			}
			zLevelDoors_.push_back(d);
		}
		// ---- v22 (#346): the level-gate index, under the key of its inputs. Staged: buildLevelGate adopts it
		// only when the key matches. A short or bad section drops just this section (it is the last one, and
		// the index can always be rebuilt), never the cache.
		levelGateCached_.clear();
		levelGateCachedKey_ = 0;
		if (!zcReadLevelGate(in, levelGateCached_, levelGateCachedKey_)) {
			levelGateCached_.clear();
			levelGateCachedKey_ = 0;
			botlog::warn("[LEVEL_GATE] cache section unreadable: the index will be rebuilt");
		}
	}

	zGraph_.finalize();
	zGraphReady_ = !zGraph_.empty();
	if (zGraphReady_) {
		uint32_t total = 0;
		for (const auto& [t, v] : fishingSpots_) {
			total += static_cast<uint32_t>(v.size());
		}
		botlog::debug("[BotFish] loaded {} spots across {} towns from cache",
		                total, fishingSpots_.size());
		botlog::debug("[HOUSE_INDEX] loaded {} houses from cache", houseInteriors_.size());
	}
	return zGraphReady_;
}

void BotEngine::saveZGraphCache() {
	int64_t mapSize = 0, mapMtime = 0;
	if (!zMapFingerprint(mapSize, mapMtime) || zGraph_.empty()) {
		return;
	}
	// Write to a temp file and rename, so a crash mid-write cannot leave a truncated cache that
	// would then be read back as a valid-but-wrong graph.
	const std::string tmp = zCachePath() + ".tmp";
	{
		std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
		if (!o) {
			return;
		}
		zcWrite(o, ZCACHE_MAGIC);
		zcWrite(o, ZCACHE_VERSION);
		zcWrite(o, mapSize);
		zcWrite(o, mapMtime);
		zcWrite(o, zDoorTables().key); // v21 (#346)
		zcWrite(o, static_cast<uint32_t>(g_zDoorStamps.size())); // v23 (#354)
		for (const auto& s : g_zDoorStamps) {
			zcWrite(o, s.x);
			zcWrite(o, s.y);
			zcWrite(o, s.z);
			zcWrite(o, s.kind);
			zcWrite(o, s.aid);
			zcWrite(o, s.uid);
		}
		const auto& portals = zGraph_.portals();
		zcWrite(o, static_cast<uint32_t>(portals.size()));
		for (const auto& p : portals) {
			zcWrite(o, static_cast<int32_t>(p.pos.x));
			zcWrite(o, static_cast<int32_t>(p.pos.y));
			zcWrite(o, static_cast<int32_t>(p.pos.z));
			zcWrite(o, static_cast<int32_t>(p.landing.x));
			zcWrite(o, static_cast<int32_t>(p.landing.y));
			zcWrite(o, static_cast<int32_t>(p.landing.z));
			zcWrite(o, static_cast<uint8_t>(p.kind));
			zcWrite(o, static_cast<uint8_t>(p.goesDown ? 1 : 0));
			zcWrite(o, static_cast<uint8_t>(p.landingForced ? 1 : 0));
		}
		zcWrite(o, static_cast<uint32_t>(zForcedLandings_.size()));
		for (const auto key : zForcedLandings_) {
			zcWrite(o, key);
		}
		zcWrite(o, static_cast<uint32_t>(zPortalComponent_.size()));
		for (const auto& [key, comp] : zPortalComponent_) {
			zcWrite(o, key);
			zcWrite(o, comp);
		}
		// ---- v2: fishing-spot index ----
		zcWrite(o, static_cast<uint32_t>(fishingSpots_.size()));
		for (const auto& [townId, spots] : fishingSpots_) {
			zcWrite(o, static_cast<uint32_t>(townId));
			zcWrite(o, static_cast<uint32_t>(spots.size()));
			for (const auto& s : spots) {
				zcWrite(o, static_cast<int32_t>(s.water.x));
				zcWrite(o, static_cast<int32_t>(s.water.y));
				zcWrite(o, static_cast<int32_t>(s.water.z));
				zcWrite(o, static_cast<int32_t>(s.stand.x));
				zcWrite(o, static_cast<int32_t>(s.stand.y));
				zcWrite(o, static_cast<int32_t>(s.stand.z));
			}
		}
		// ---- v10: house-interior index ----
		// z is written once per floor and the tiles carry only x/y, since a floor bucket is by
		// definition single-z. The three lists are written in a fixed order the reader mirrors.
		zcWrite(o, static_cast<uint32_t>(houseInteriors_.size()));
		for (const auto& [houseId, interior] : houseInteriors_) {
			zcWrite(o, static_cast<uint32_t>(houseId));
			zcWrite(o, static_cast<uint32_t>(interior.townId));
			zcWrite(o, static_cast<int32_t>(interior.entry.x));
			zcWrite(o, static_cast<int32_t>(interior.entry.y));
			zcWrite(o, static_cast<int32_t>(interior.entry.z));
			zcWrite(o, static_cast<uint32_t>(interior.floors.size()));
			for (const auto& [z, floor] : interior.floors) {
				zcWrite(o, static_cast<uint8_t>(z));
				const std::vector<Position>* lists[3] = { &floor.idleTiles, &floor.dummyTiles, &floor.lockerTiles };
				for (const auto* list : lists) {
					zcWrite(o, static_cast<uint32_t>(list->size()));
					for (const auto& p : *list) {
						zcWrite(o, static_cast<int32_t>(p.x));
						zcWrite(o, static_cast<int32_t>(p.y));
					}
				}
			}
		}
		// ---- v12 (#137): flood-passability bitmap, one record per stored block ----
		zcWrite(o, zPass_.blockCount());
		zPass_.forEachBlock([&](int32_t bsx, int32_t bsy, uint8_t bz, uint32_t id) {
			zcWrite(o, bsx);
			zcWrite(o, bsy);
			zcWrite(o, bz);
			for (int k = 0; k < 4; ++k) {
				zcWrite(o, zPass_.bits[static_cast<size_t>(id) * 4 + k]);
			}
		});
		// ---- v13 (#138): component labels (block ids are canonical, = the order just written) ----
		zcWrite(o, zLab_.components);
		zcWrite(o, static_cast<uint32_t>(zLab_.blockLab.size()));
		o.write(reinterpret_cast<const char*>(zLab_.blockLab.data()),
		        static_cast<std::streamsize>(zLab_.blockLab.size() * sizeof(uint32_t)));
		zcWrite(o, static_cast<uint32_t>(zLab_.pool.size()));
		o.write(reinterpret_cast<const char*>(zLab_.pool.data()), static_cast<std::streamsize>(zLab_.pool.size() * sizeof(uint32_t)));
		// ---- v14 (#139): adjacency walk steps + the key of the adjacency they belong to ----
		zcWrite(o, zAdjStepsKey_);
		zcWrite(o, static_cast<uint32_t>(zAdjSteps_.size()));
		o.write(reinterpret_cast<const char*>(zAdjSteps_.data()), static_cast<std::streamsize>(zAdjSteps_.size() * sizeof(uint16_t)));
		// ---- v19 (#344): level doors ----
		zcWrite(o, static_cast<uint32_t>(zLevelDoors_.size()));
		for (const auto& d : zLevelDoors_) {
			zcWrite(o, d.x);
			zcWrite(o, d.y);
			zcWrite(o, d.z);
			zcWrite(o, d.req);
		}
		// ---- v22 (#346): the level-gate index ----
		zcWriteLevelGate(o, levelGate_, levelGateKey_);
		if (!o) {
			return;
		}
	}
	std::error_code ec;
	std::filesystem::rename(tmp, zCachePath(), ec);
	if (ec) {
		std::filesystem::remove(tmp, ec);
	}
}

void BotEngine::buildZPortalGraph() {
	const int64_t t0 = botMonoMs();
	s_zPortalBlacklist.clear();
	s_plannedFc.clear();
	g_zPassActive = nullptr;
	zPass_.clear();
	zLab_.clear();
	zAdjStepsCached_.clear();
	zAdjStepsCachedKey_ = 0;
	zLevelDoors_.clear();
	levelGate_.clear();
	levelGateCached_.clear();
	levelGateCachedKey_ = 0;
	g_zDoorStamps.clear(); // #354: the load or the sweep below fills it
	// Reuse the cached graph when the map has not changed. This is what keeps /cavebot reload
	// from freezing the server for ~22s.
	if (loadZGraphCache()) {
		botlog::debug("[ZGRAPH] loaded from cache: portals={} anchors={} in {} ms (map unchanged)",
		                zGraph_.size(), zPortalComponent_.size(), botMonoMs() - t0);
		g_zPassActive = zPass_.built() ? &zPass_ : nullptr;
		botlog::debug("[ZPASS] loaded from cache: blocks={} passableCells={} MB={:.1f}", zPass_.blockCount(),
		                zPass_.passableCells(), zPass_.bytes() / 1048576.0);
		buildZAdjacency();
		buildZOracle();
		buildLevelGate(); // #346: before the save below, which persists its index
		if (zAdjStepsComputed_ || levelGateComputed_) {
			saveZGraphCache(); // the cached steps / level-gate index did not match: persist the new ones
		}
		return;
	}
	g_zDoorStamps.clear(); // a load that failed after reading them must not leave them for the sweep to append to
	zGraph_.clear();
	zGraphReady_ = false;

	// Sector sweep over the plausible world extent. getMapSector is an
	// unordered_map find — absent sectors cost ~nothing. otservbr-global lives
	// well inside [30000,35000)²; the margin future-proofs custom areas.
	constexpr int32_t SWEEP_MIN = 24576, SWEEP_MAX = 40960;
	std::vector<botnav::ZPortal> cellPortals;
	uint32_t sectorsSeen = 0, cellsSeen = 0;
	// Raw water cells harvested during the sweep; turned into stand-tile spots afterwards so
	// the expensive per-candidate work (neighbour probes, town assignment) runs on a thinned
	// set rather than on ~2M tiles.
	std::vector<Position> waterCells;
	// Same idea for house interiors: collect raw classified cells here, bucket them into
	// houseInteriors_ afterwards. ~800 bot-owned houses of ~100-200 tiles each, so this stays
	// small next to waterCells.
	std::vector<HouseCell> houseCells;
	// #346: quest / level door census (non-house cells), logged as [DOOR_CENSUS] after the sweep.
	struct {
		uint32_t questDoors = 0, questAid0 = 0, questSealed = 0, questTableAid0 = 0, questUid = 0;
		uint32_t levelDoors = 0, levelAid0 = 0, levelTableAid0 = 0;
		uint32_t questOnLevelItem = 0; // a quest aid on a level-door item (isQuestAidOnLevelDoor)
	} census;

	for (int32_t sx = SWEEP_MIN; sx < SWEEP_MAX; sx += SECTOR_SIZE) {
		for (int32_t sy = SWEEP_MIN; sy < SWEEP_MAX; sy += SECTOR_SIZE) {
			MapSector* sector = g_game().map.getMapSector(static_cast<uint32_t>(sx), static_cast<uint32_t>(sy));
			if (!sector) {
				continue;
			}
			sectorsSeen++;
			for (uint8_t z = 0; z < MAP_MAX_LAYERS; ++z) {
				const auto& floor = sector->getFloor(z);
				if (!floor) {
					continue;
				}
				// #137 B: this sector-floor's passability bits, from the cell the sweep already holds.
				uint64_t passW[4] = { 0, 0, 0, 0 };
				for (int32_t i = 0; i < SECTOR_SIZE; ++i) {
					for (int32_t j = 0; j < SECTOR_SIZE; ++j) {
						// Upstream #4023 split the floor's (tile, cache) pair grid into a tile grid and
						// a raw BasicTile* cache grid; read both under one shared lock per cell.
						auto pairTC = botcompat::getTileAndCache(floor, static_cast<uint16_t>(sx + i), static_cast<uint16_t>(sy + j));
						if (!pairTC.tile && !pairTC.cachedTile) {
							continue;
						}
						cellsSeen++;
						ZCell c { std::move(pairTC.tile), pairTC.cachedTile, sx + i, sy + j, z };
						ZDoorGate cellGate; // #344: a closed level door here feeds the level-gate index
						if (zFloodPassableCellEx(c, &cellGate, nullptr)) {
							const uint32_t cell = botnav::ZPassBitmap::cellOf(sx + i, sy + j);
							passW[cell >> 6] |= uint64_t(1) << (cell & 63);
						}
						cellPortals.clear();
						zClassifyCell(sx + i, sy + j, z, c, cellPortals);
						for (const auto& p : cellPortals) {
							zGraph_.add(p);
						}
						// BOT_HOUSE_VISIT: harvest house interiors from this same sweep, for the
						// reason spelled out for fishing below — the sector walk is already paid
						// for, and a standalone Map::getTile pass would materialize tiles.
						// House membership is one field read (BasicTile::houseId) or one virtual
						// call (Tile::getHouse), and only cells that ARE house cells — a tiny
						// fraction of 18M — pay for the item-list classification.
						const uint32_t houseId = c.tile
							? (c.tile->getHouse() ? c.tile->getHouse()->getId() : 0)
							: (c.cached ? c.cached->houseId : 0);
						if (cellGate.kind == BotDoorKind::LEVEL || cellGate.kind == BotDoorKind::QUEST) {
							// #354 item 1: the raw aid / uid this door had, re-read on every cache load.
							ZDoorStamp stamp;
							if (zDoorStampAt(sx + i, sy + j, z, stamp)) {
								g_zDoorStamps.push_back(stamp);
							}
						}
						if (cellGate.kind == BotDoorKind::LEVEL && houseId == 0) {
							zLevelDoors_.push_back(botnav::LevelDoor { sx + i, sy + j, z,
								static_cast<uint16_t>(cellGate.aid > 1000 ? cellGate.aid - 1000 : botnav::LEVEL_GATE_NOBODY) });
							++census.levelDoors;
							census.levelAid0 += cellGate.aid == 0 ? 1 : 0;
							census.levelTableAid0 += cellGate.fromTable ? 1 : 0;
						} else if (cellGate.kind == BotDoorKind::QUEST && houseId == 0) {
							++census.questDoors;
							census.questAid0 += (cellGate.aid == 0 || cellGate.fromTable) ? 1 : 0;
							census.questTableAid0 += cellGate.fromTable ? 1 : 0;
							census.questUid += (cellGate.aid == 0 && cellGate.uid != 0) ? 1 : 0;
							census.questSealed += zDoorSealed(cellGate) ? 1 : 0;
							if (cellGate.questOnLevelItem) {
								++census.questOnLevelItem;
								botlog::debug("[QUEST_DOOR_BYPASS] census: quest aid {} on level-door item at ({},{},{}) -> quest door, bots pass",
									cellGate.aid, sx + i, sy + j, z);
							}
						}
						if (houseId != 0) {
							HouseCell hc;
							hc.houseId = houseId;
							hc.pos = Position(static_cast<uint16_t>(sx + i),
							                  static_cast<uint16_t>(sy + j), z);
							zClassifyHouseCell(c, hc.walkable, hc.dummy, hc.locker);
							if (hc.walkable || hc.dummy || hc.locker) {
								houseCells.push_back(hc);
							}
						}
						// BOT_SUPPLY_REALISM: harvest fishing spots from the SAME sweep. The
						// sector walk and the ground-id read are already paid for here; doing
						// this as a separate pass would mean either a second 18M-cell walk or
						// a Map::getTile sweep, and getTile MATERIALIZES tiles from the
						// BasicTile cache (see this file's header) — hundreds of MB of RAM for
						// an index we can collect for the cost of an id compare. zCellIsClearWater
						// (not the raw ground-id test) is what keeps a ship — an item stacked ON
						// water ground — out of the index; see that function's own comment.
						// Water INSIDE a house is not a fishing spot. It was harmless while bots
						// could not enter houses — the tile simply never became reachable — but
						// the moment house access lands, a private canal or dock would become a
						// live _fishing POI for any bot with botFishPct, independent of the house
						// feature's own roll, and hold it there for a whole casting session. The
						// PZ-roam transit into a house is accepted; a bot fishing in somebody's
						// living room for five minutes is not.
						if (houseId == 0 && zCellIsClearWater(c)) {
							// Keep only SHORELINE water — a tile with at least one non-water
							// cardinal neighbour. Without this pre-filter the grid-thinning below
							// picks an arbitrary representative per 12x12 cell, which for open
							// water and for wide canals is almost always a mid-water tile with no
							// walkable neighbour: measured 91% of thinned candidates discarded as
							// noStandTile, which reduced Venore (a canal city) to ONE usable spot
							// and left Ankrahmun with nothing above z15. Filtering to shore first
							// makes every thinned representative a viable candidate.
							bool isShore = false;
							static const int32_t kCx[4] = { 0, 0, -1, 1 };
							static const int32_t kCy[4] = { -1, 1, 0, 0 };
							for (int n = 0; n < 4 && !isShore; ++n) {
								const ZCell nc = zCellAt(sx + i + kCx[n], sy + j + kCy[n], z);
								if (!nc.exists()) {
									continue;
								}
								const uint16_t ngid = zGroundIdAt(nc);
								if (ngid != 0 && !isFishableWaterId(ngid)) {
									isShore = true;
								}
							}
							if (isShore) {
								waterCells.push_back(Position(static_cast<uint16_t>(sx + i),
								                             static_cast<uint16_t>(sy + j), z));
							}
						}
					}
				}
				zPass_.addRaw(sx / SECTOR_SIZE, sy / SECTOR_SIZE, z, passW);
			}
		}
	}

	zGraph_.finalize();
	zGraphReady_ = !zGraph_.empty();
	{
		// #346 item 4. sealed = walls in every map-wide layer. tableAid0 = the startup table gives the door
		// an aid it did not carry yet when the sweep read it (0 = the startup script ran before the sweep).
		const auto& dt = zDoorTables();
		botlog::debug("[DOOR_CENSUS] quest: doors={} aid0={} sealed={} uidOnly={} tableAid0={} onLevelItem={} | level: doors={} aid0={} tableAid0={} "
			"| startup tables: files={} questRows={} uniqueRows={} levelRows={} itemRows={} key={:016x} | stamps={}",
			census.questDoors, census.questAid0, census.questSealed, census.questUid, census.questTableAid0, census.questOnLevelItem, census.levelDoors,
			census.levelAid0, census.levelTableAid0, dt.files, dt.questRows, dt.uniqueRows, dt.levelRows,
			dt.itemRows, dt.key, g_zDoorStamps.size());
	}
	botlog::debug("[ZGRAPH] portals={} sectors={} cells={} built in {} ms",
	                zGraph_.size(), sectorsSeen, cellsSeen, botMonoMs() - t0);
	{
		const int64_t tp = botMonoMs();
		zPass_.finalize();
		g_zPassActive = zPass_.built() ? &zPass_ : nullptr;
		botlog::debug("[ZPASS] built: blocks={} passableCells={} MB={:.1f} in {} ms", zPass_.blockCount(),
		                zPass_.passableCells(), zPass_.bytes() / 1048576.0, botMonoMs() - tp);
	}

	buildFishingSpotIndex(waterCells);
	buildHouseInteriorIndex(houseCells);

	// Index the force-placed landings so legCost can gate them cheaply (set lookup first, the
	// tile probe only on a hit).
	zForcedLandings_.clear();
	for (const auto& p : zGraph_.portals()) {
		if (p.landingForced) {
			zForcedLandings_.insert(botTileKey(p.landing));
		}
	}

	// ---- Per-floor connected components, projected onto portal anchors only ----
	// This is what makes portal SELECTION correct: Dijkstra's interior edges become a true
	// connectivity test instead of a straight-line guess. Only floors that actually anchor a
	// portal get flooded, and the per-floor label map is transient, so peak memory is one
	// floor's walkable cells rather than the whole ~18M-cell map.
	const int64_t t1 = botMonoMs();
	zPortalComponent_.clear();
	zLab_.clear();
	bool hasPortalOnFloor[MAP_MAX_LAYERS] = {};
	// Position::z is uint8_t, so a bad landing z (an underflowed z-1 == 255, say) indexes
	// 239 bytes past this 16-byte array and silently corrupts the neighbouring local —
	// which is exactly the startup SIGSEGV ASan caught here. zClassifyCell no longer emits
	// such portals; this stays as the backstop so a future producer bug degrades a route
	// instead of smashing the stack.
	uint32_t droppedOutOfRange = 0;
	auto markFloor = [&](uint8_t fz) {
		if (fz < MAP_MAX_LAYERS) {
			hasPortalOnFloor[fz] = true;
		} else {
			++droppedOutOfRange;
		}
	};
	for (const auto& p : zGraph_.portals()) {
		markFloor(p.pos.z);
		markFloor(p.landing.z);
	}
	if (droppedOutOfRange > 0) {
		botlog::error("[ZGRAPH] {} portal endpoint(s) had an out-of-range z (>= {}) — dropped from "
			"the per-floor component pass; this indicates a portal-producer bug",
			droppedOutOfRange, static_cast<int>(MAP_MAX_LAYERS));
	}
	uint32_t labeledCells = 0, floorsLabeled = 0, componentsTotal = 0;
	for (uint8_t z = 0; z < MAP_MAX_LAYERS; ++z) {
		if (!hasPortalOnFloor[z]) {
			continue;
		}
		++floorsLabeled;
		// #137: dense labels over the bitmap instead of an unordered_map keyed by cell, and bit tests
		// instead of zFloodPassableAt. Same scan order (sector sx-major, then cell x-major) and the
		// same 8-neighbour flood, so the partition AND the component ids are unchanged -- compare the
		// [ZCOMP] line against a v11 build.
		ZFloorLabels label(zPass_, z);
		uint32_t nextComponent = 0;
		std::vector<std::pair<int32_t, int32_t>> queue;
		for (int32_t sx = SWEEP_MIN; sx < SWEEP_MAX; sx += SECTOR_SIZE) {
			for (int32_t sy = SWEEP_MIN; sy < SWEEP_MAX; sy += SECTOR_SIZE) {
				const int64_t blk = zPass_.blockOf(sx, sy, z);
				if (blk < 0) {
					continue; // absent, or no passable cell: nothing to label
				}
				for (int32_t i = 0; i < SECTOR_SIZE; ++i) {
					for (int32_t j = 0; j < SECTOR_SIZE; ++j) {
						const int32_t x = sx + i, y = sy + j;
						if (!zPass_.bitAt(blk, botnav::ZPassBitmap::cellOf(x, y))) {
							continue;
						}
						uint32_t* s0 = label.slot(x, y);
						if (*s0 != ZFloorLabels::NONE) {
							continue;
						}
						const uint32_t compId = nextComponent++;
						*s0 = compId;
						++label.labelled;
						queue.clear();
						queue.push_back({ x, y });
						while (!queue.empty()) {
							auto [cx, cy] = queue.back();
							queue.pop_back();
							for (const auto& d : kNbrOffsets) {
								const int32_t nx = cx + d[0], ny = cy + d[1];
								if (!zPass_.passable(nx, ny, z)) {
									continue;
								}
								uint32_t* ns = label.slot(nx, ny);
								if (*ns != ZFloorLabels::NONE) {
									continue;
								}
								*ns = compId;
								++label.labelled;
								queue.push_back({ nx, ny });
							}
						}
					}
				}
			}
		}
		for (const auto& p : zGraph_.portals()) {
			if (p.pos.z == z) {
				const int32_t cid = zLabelOf(label, p.pos.x, p.pos.y);
				if (cid >= 0) {
					zPortalComponent_[botTileKey(p.pos)] = static_cast<uint32_t>(cid);
				}
			}
			if (p.landing.z == z) {
				const int32_t cid = zLabelOf(label, p.landing.x, p.landing.y);
				if (cid >= 0) {
					zPortalComponent_[botTileKey(p.landing)] = static_cast<uint32_t>(cid);
				}
			}
		}
		// BOT_SUPPLY_REALISM: reachability filter for fishing spots, run HERE because this is the
		// only place the per-floor component labels exist (they are transient by design — see the
		// peak-memory note above). The bounded islet flood in buildFishingSpotIndex catches sand-
		// bars; this catches the bigger case it cannot: a stand tile on the far side of a bay,
		// walkable and part of real terrain but in a different connected component from the town.
		//
		// Kept when the spot's component either holds the owning town's temple (same floor: an
		// exact same-component test) or holds a portal anchor (other floors: it is at least
		// connected to the rest of the world, and the planner validates the actual route at run
		// time and gives up cleanly if there is none).
		{
			// Reference components per town = where that town's POIs actually are on THIS floor.
			// The temple position alone is not a usable reference: Edron's temple is on z8 while
			// its shoreline is on z7, so a temple-only test left every Edron spot falling through
			// to the weak anchor branch — which is how (33156,31903,7), the tile that started
			// this, survived two earlier filters. cityPOIs_ holds the depot/temple/boat/shop
			// positions bots genuinely walk to, so "same component as a POI of this town on this
			// floor" is exactly the property we need.
			std::unordered_map<uint32_t, std::unordered_set<int32_t>> refCompByTown;
			for (const auto& [tid, pois] : cityPOIs_) {
				for (const auto& poi : pois) {
					if (poi.pos.z != z) {
						continue;
					}
					const int32_t cid = zLabelOf(label, poi.pos.x, poi.pos.y);
					if (cid >= 0) {
						refCompByTown[tid].insert(cid);
					}
				}
			}
			for (const auto& [tid, town] : g_game().map.towns.getTowns()) {
				if (!town) {
					continue;
				}
				const auto tp = town->getTemplePosition();
				if (tp.z != z) {
					continue;
				}
				const int32_t cid = zLabelOf(label, tp.x, tp.y);
				if (cid >= 0) {
					refCompByTown[tid].insert(cid);
				}
			}
			std::unordered_set<int32_t> anchoredComp;
			for (const auto& p : zGraph_.portals()) {
				if (p.pos.z == z) {
					const int32_t c = zLabelOf(label, p.pos.x, p.pos.y);
					if (c >= 0) {
						anchoredComp.insert(c);
					}
				}
				if (p.landing.z == z) {
					const int32_t c = zLabelOf(label, p.landing.x, p.landing.y);
					if (c >= 0) {
						anchoredComp.insert(c);
					}
				}
			}
			for (auto& [townId, spots] : fishingSpots_) {
				auto tIt = refCompByTown.find(townId);
				const size_t before = spots.size();
				std::erase_if(spots, [&](const FishingSpot& s) {
					if (s.stand.z != z) {
						return false; // not this floor's problem
					}
					const int32_t c = zLabelOf(label, s.stand.x, s.stand.y);
					if (c < 0) {
						return true; // not floodable at all
					}
					// Keep when EITHER the component holds one of this town's POIs (plain
					// same-floor walk) OR it holds a portal anchor (enterable by a floor change).
					// The second arm is not a fallback — it is the Venore case: that city's canal
					// shore is on z7 but in a component you can only enter by going down stairs or
					// a trapdoor, so a POI-only test dropped all of it and left Venore with two
					// spots. Reaching it is exactly what the portal graph and the planner's tier 3
					// exist for, and a route that turns out not to exist still degrades safely
					// through the normal pathFailCount give-up.
					if (anchoredComp.find(c) != anchoredComp.end()) {
						return false;
					}
					if (tIt != refCompByTown.end() && !tIt->second.empty()) {
						return tIt->second.find(c) == tIt->second.end();
					}
					return true; // no POI on this floor and no way in — genuinely stranded
				});
				zFishDropped_ += static_cast<uint32_t>(before - spots.size());
			}
		}

		// #138 C': keep this floor's labels (global ids = this floor's base + the local id) instead of
		// discarding them, compressed per block (see botnav::ZCompLabels).
		{
			const auto& fi = zPass_.floors[z];
			uint32_t cellsBuf[256];
			for (uint32_t b = 0; b < fi.count; ++b) {
				const uint32_t* src = &label.lab[static_cast<size_t>(b) * 256];
				for (int c = 0; c < 256; ++c) {
					cellsBuf[c] = src[c] == ZFloorLabels::NONE ? botnav::ZCompLabels::NONE : componentsTotal + src[c];
				}
				zLab_.setBlock(fi.first + b, cellsBuf);
			}
		}
		labeledCells += static_cast<uint32_t>(label.size());
		componentsTotal += nextComponent;
	}
	zLab_.components = componentsTotal;
	if (zLab_.blockLab.size() < zPass_.blockCount()) {
		zLab_.blockLab.resize(zPass_.blockCount(), botnav::ZCompLabels::NONE);
	}
	botlog::debug("[ZCOMP] floors={} components={} anchors={} labeledCells={} mixedBlocks={} labelsMB={:.1f} in {} ms",
	                floorsLabeled, componentsTotal, zPortalComponent_.size(), labeledCells, zLab_.mixedBlocks,
	                zLab_.bytes() / 1048576.0, botMonoMs() - t1);
	{
		uint32_t kept = 0;
		for (const auto& [t, v] : fishingSpots_) {
			kept += static_cast<uint32_t>(v.size());
		}
		botlog::debug("[BotFish] reachability filter: dropped {} unreachable spot(s), {} remain "
		                "across {} town(s)", zFishDropped_, kept, fishingSpots_.size());
	}
	// Persist so the next reload (and the next restart) skips all of the above. After the adjacency:
	// its walk steps (#139) are part of the cache.
	buildZAdjacency();
	buildZOracle();
	buildLevelGate(); // #346: before the save, which persists its index
	saveZGraphCache();
}

// ============================================================================
// Planner + blacklist
// ============================================================================

bool BotEngine::zPortalBlacklisted(const Position& portalPos) {
	auto it = s_zPortalBlacklist.find(botTileKey(portalPos));
	if (it == s_zPortalBlacklist.end()) {
		return false;
	}
	if (OTSYS_TIME() >= it->second) {
		s_zPortalBlacklist.erase(it);
		return false;
	}
	return true;
}

int64_t BotEngine::zPortalBlacklistStamp(const Position& portalPos) {
	if (!zPortalBlacklisted(portalPos)) return 0;
	return s_zPortalBlacklist.at(botTileKey(portalPos));
}

void BotEngine::zBlacklistPortal(const Position& portalPos, const char* site) {
	s_zPortalBlacklist[botTileKey(portalPos)] = OTSYS_TIME() + Z_BLACKLIST_MS;
	// Quarantining a portal can delete the ONLY route between two areas, so every entry is worth
	// seeing. `site` names the call site so a spurious-blacklist source is identifiable from the
	// journal alone.
	botlog::debug("[ZBLACKLIST] portal=({},{},{}) site={} total={}",
	                portalPos.x, portalPos.y, portalPos.z, site, s_zPortalBlacklist.size());
}

// ---- Failed-z-plan negative cache (2026-08-21) ----
//
// A FAILING z-plan is the expensive one, and it repeats. Live capture during an operator
// walkaround into Venore:
//
//   [ZPLAN_SLOW] 2313ms (32958,32053,6)->(32911,32081,10) hops=0 targetFlood=18
//   [ZPLAN_SLOW] 3096ms (32958,32053,6)->(32911,32081,10) hops=0 targetFlood=18
//   [ZPLAN_SLOW] 3545ms (32960,32060,7)->(32911,32081,10) hops=0 targetFlood=18
//   [TICK_SLOW]  body=6001ms
//
// Same unreachable destination, re-planned every tick by two bots, producing 5-6 SECOND tick
// bodies -- a hard freeze for anyone online. targetFlood=18 says the destination is an 18-cell
// enclosed pocket; there is no route and there never will be, but nothing remembered that.
//
// Why failures cost seconds while successes do not: interior legs are O(1) component compares,
// but an UNLABELLED portal pays a fresh, deliberately uncached LocalReach flood per leg
// evaluation -- and a failing Dijkstra exhausts the whole graph, so it prices the maximum number
// of legs. Capping Z_END_LEG_BUDGET is NOT the fix: both floods above finished far under it
// (4001 and 18 against a 30000 budget), so they stopped on geometry, and lowering the budget
// re-introduces the documented "48-tile Thais leg wrongly unreachable" bug.
//
// Two inputs make a naive cache actively harmful, so both are handled explicitly:
//
//   justUsed  -- the per-BOT anti-ping-pong guard (Z_LAST_PORTAL_GUARD_MS, 60s) is applied in
//                BOTH passes. A bot whose only route runs back through the staircase it just
//                used fails for a reason personal and temporary to it. Caching that globally
//                would strand every other bot heading to the same place. So: never insert while
//                justUsed is set.
//   forceGraph -- poisons the direct from->target leg (see legCost). A forceGraph=true failure
//                says nothing about forceGraph=false, so it is part of the key, not ignored.
//
// Insertion also waits until the blacklist-free second pass has failed (or been proven
// redundant), which makes a cached verdict independent of blacklist state -- so blacklist expiry
// never has to invalidate anything.
//
// File-scope static, not inline: this is used only by zPlanFullRoute in this one TU, so a
// per-TU copy is not merely harmless, it is the whole scope. It also means the cache dies with
// the engine on every reload, which is exactly the invalidation the portal graph needs (the
// graph is built once per engine load and there is no generation counter to key against).
namespace {

// Source is quantized because the failing bot drifts between attempts -- (32958,32053) and
// (32960,32060) above are the same bot two seconds apart. Without quantization each step mints a
// fresh cache miss and the spin continues. z is kept RAW: reachability changes completely
// between floors, and the evidence spans z=6 and z=7 for one destination.
constexpr int32_t Z_NEG_SRC_QUANTUM = 24;
constexpr int64_t Z_NEG_TTL_MS = 90 * 1000;
constexpr size_t Z_NEG_CACHE_MAX = 256;

struct ZNegEntry {
	uint64_t srcKey = 0;    // stored so a hash collision is detected rather than acted on
	uint64_t tgtKey = 0;
	bool forceGraph = false;
	int64_t expiresAt = 0;
	// 0 = global verdict (unreachable for everyone). Non-zero = this bot only, because the
	// failure was caused by its own justUsed guard. Verified on lookup: a per-bot entry must
	// never suppress another bot's plan, which would be the stranding bug this design avoids.
	uint32_t guid = 0;
};

std::unordered_map<uint64_t, ZNegEntry> s_zNegCache;
uint64_t s_zNegHits = 0;
int64_t s_zNegLastLogMs = 0;

inline uint64_t zNegSrcKey(const Position& from) {
	const int32_t qx = (static_cast<int32_t>(from.x) / Z_NEG_SRC_QUANTUM) * Z_NEG_SRC_QUANTUM;
	const int32_t qy = (static_cast<int32_t>(from.y) / Z_NEG_SRC_QUANTUM) * Z_NEG_SRC_QUANTUM;
	return (static_cast<uint64_t>(qx) << 24) ^ (static_cast<uint64_t>(qy) << 8)
		^ static_cast<uint64_t>(from.z);
}

inline uint64_t zNegHash(uint64_t srcKey, uint64_t tgtKey, bool forceGraph) {
	return srcKey * 1000003ull ^ (tgtKey + 0x9e3779b97f4a7c15ull)
		^ (forceGraph ? 0x5bf03635ull : 0ull);
}

// ---- Aborted-plan backoff (#116) ----
//
// The negative cache above deliberately records nothing for an ABORTED plan: an abort means
// "ran out of time", not "unreachable", and caching it as a failure would strand a reachable
// destination. But nothing else remembered an abort either, so a pair whose search cannot finish
// inside Z_PLAN_SEARCH_BUDGET_MS was simply re-planned on the caller's next attempt. Measured on
// the 2026-11-18 baseline (botperf S2):
//
//   [ZPLAN_SLOW] ABORTED 84ms (32958,32076,7)->(32818,32029,7) hops=0 startFlood=89 targetFlood=0
//
// repeated every ~500 ms for one bot at 44-85 ms each -- the four worst ticks of the run. The
// "the floods it computed stay cached, so the retry resumes cheaply" assumption does not hold
// once the search touches more unlabelled portals than Z_REACH_CACHE_MAX (128) can keep: each
// retry re-floods what the previous one evicted and aborts at the same depth.
//
// So repeated aborts arm a per-PAIR backoff (same quantized key as the negative cache: the cost is
// a property of the geometry, not of which bot asks). While it is armed the planner answers
// "backoff" in O(1) -- reported to the audit as its own result and, like a deferral, never as a
// failure: it records no negative, counts as no plan failure and blacklists nothing, and callers
// read it as "wait" (lastZPlanWasWait). The entry is forgotten as soon as one attempt for the pair
// completes (ok or a genuine fail) or after Z_ABORT_FORGET_MS of silence.
//
// The FIRST abort never arms it, and neither do aborts that still computed new floods, up to
// Z_ABORT_FREE_RETRIES in a row (#116 review): a cold plan routinely needs a few ~30 ms floods,
// each abort leaves them in zReachCache_, and the retry then finishes cheaply. Backing that off
// would turn a plan that used to succeed a tick later into a 2 s wait. What is backed off is the
// pattern that never converges: an abort with no new cache entries, or a run of aborts past the
// cap (cache thrash -- the baseline pair re-flooded what the previous attempt had evicted, every
// time). The window then doubles, 2 s .. 60 s.
//
// An abort while the bot's own justUsed exclusion was active is keyed to that bot only: the
// exclusion changes which portals the search may take, so its cost says nothing about the pair
// for anyone else.
// Consecutive aborts that may still get a free retry while each one keeps adding floods to the
// cache (#116 review 3: a large cold first journey can need several rounds of floods). An abort
// that added nothing arms the backoff at once from the second abort on, whatever this says.
constexpr uint32_t Z_ABORT_FREE_RETRIES = 4;
// Leg-pricer hard cut = search budget (15 ms) + this = 35 ms (#116 review round 2). The check runs
// before each leg; the leg's own flood (<= Z_END_LEG_BUDGET cells, ~30 ms cold) is not interrupted,
// because cutting a flood mid-way would cache a partial, wrong reachability set. Worst case is
// therefore ~35 ms + one cold flood (~65 ms), against the 81-85 ms baseline ticks and the 3284 ms
// runaway. A plan needing more cold floods than that completes on a free retry from the cached ones.
constexpr int64_t Z_PLAN_LEG_EXTRA_BUDGET_MS = 20;
constexpr int64_t Z_ABORT_BACKOFF_BASE_MS = 2000;
constexpr int64_t Z_ABORT_BACKOFF_MAX_MS = 60000;
constexpr int64_t Z_ABORT_FORGET_MS = 5 * 60 * 1000;
constexpr size_t Z_ABORT_CACHE_MAX = 256;

struct ZAbortEntry {
	uint64_t srcKey = 0;   // stored so a hash collision is detected rather than acted on
	uint64_t tgtKey = 0;
	bool forceGraph = false;
	uint32_t streak = 0;   // consecutive aborts for this pair
	int64_t retryAtMs = 0; // OTSYS_TIME() before which the pair is not re-planned (0 = free retry)
	int64_t lastAbortMs = 0;
	uint32_t guid = 0;     // 0 = shared verdict; non-zero = this bot only (justUsed was active)
	uint32_t armedCount = 0; // backoffs armed so far for this streak (drives the doubling)
	// #310: the abort that armed the current backoff STALLED (see ZStallEntry): the retry after the
	// backoff would run the same search over the same cached floods and stop at the same depth.
	bool stalled = false;
};

std::unordered_map<uint64_t, ZAbortEntry> s_zAbortBackoff;
uint64_t s_zAbortBackoffHits = 0;
int64_t s_zAbortBackoffLastLogMs = 0;

// ---- Stalled-plan memory (#310) ----
//
// An abort that computed no new flood (zReachMisses_ unchanged) spent its whole slice in the graph
// search over floods that were all cached already. The search is deterministic for a (from, target,
// forceGraph) and the exclusions that make it personal (keyed per bot, as below), so the next
// attempt repeats it and stops at the same depth: it cannot change. Measured live (round 14, 12 h,
// 2026-12-02/03): (32815,31278,5)->(32835,31272,7) in Yalahar, a NO-ROUTE pair offline, stalled for
// 6 bots in 5 episodes 26 s to 3 h apart; each episode paid its free retry again (2-5 PROCBOT_SLOW
// ticks per off-floor waypoint), because the #116 entry is forgotten after Z_ABORT_FORGET_MS and the
// first abort of a new streak is always free.
//
// So a stalled arm also records the pair here, keyed on the EXACT from tile (not the 24-tile
// quantum of the caches above: a neighbouring tile may sit in another pocket and plan in one slice).
// A later abort of a remembered pair arms the backoff at once instead of taking its free retry. It
// never suppresses a search: the first attempt of every episode still runs, and any attempt that
// completes (ok or fail) forgets the pair. The portal graph does not change during an engine load and
// the floods a stalled search used were all cached, so the TTL bounds the memory rather than tracking
// an invalidation: 6 h spans the live episode gaps (26 s .. 3 h 16 min); 5 min (Z_ABORT_FORGET_MS)
// spanned only the first two.
constexpr int64_t Z_STALL_MEMORY_MS = 6 * 60 * 60 * 1000;
constexpr size_t Z_STALL_MEMORY_MAX = 256;

struct ZStallEntry {
	Position from;           // exact tile, stored so a hash collision is detected rather than acted on
	uint64_t tgtKey = 0;
	bool forceGraph = false;
	uint32_t guid = 0;       // 0 = shared; non-zero = this bot only (the same rule as ZAbortEntry)
	int64_t untilMs = 0;
};

std::unordered_map<uint64_t, ZStallEntry> s_zStallMemory;

inline uint64_t zStallKey(const Position& from, uint64_t tgtKey, bool forceGraph, uint32_t guid) {
	return botTileKey(from) * 1000003ull ^ (tgtKey + 0x9e3779b97f4a7c15ull) ^ (forceGraph ? 0x5bf03635ull : 0ull)
		^ (guid * 0x9e3779b1ull);
}

// The live entry for exactly this pair, or nullptr (an expired one is erased on the way).
const ZStallEntry* zStallFind(const Position& from, uint64_t tgtKey, bool forceGraph, uint32_t guid, int64_t nowMs) {
	auto it = s_zStallMemory.find(zStallKey(from, tgtKey, forceGraph, guid));
	if (it == s_zStallMemory.end()) {
		return nullptr;
	}
	const ZStallEntry& e = it->second;
	if (e.untilMs <= nowMs) {
		s_zStallMemory.erase(it);
		return nullptr;
	}
	return (e.from == from && e.tgtKey == tgtKey && e.forceGraph == forceGraph && e.guid == guid) ? &e : nullptr;
}

} // namespace

// #346: bots never level from experience (Player::addExperience skips them, 54a1ff772), but the level
// still changes while a bot is awake: player:setLevel from Lua or a GM, removeExperience, a death loss,
// `/cavebot <bot> setlevel`. Before this, cachedLevel was written at register / activate / wake only,
// so such a bot kept its old door and room gate (and hunt / party eligibility) until it woke again.
bool BotEngine::syncBotLevel(BotState& bot, const Player& player, const char* site) {
	const uint32_t now = player.getLevel();
	if (now == bot.cachedLevel) {
		return false;
	}
	const uint32_t was = bot.cachedLevel;
	bot.cachedLevel = now;
	if (was == 0) {
		return true; // first fill at registration, not a change
	}
	++s_levelSyncChanges;
	// Verdicts this bot got at the old level.
	size_t hops = 0;
	if (auto it = s_gateRefusedHops.find(bot.guid); it != s_gateRefusedHops.end()) {
		hops = it->second.size();
		s_gateRefusedHops.erase(it);
	}
	const uint32_t guid = bot.guid;
	const size_t neg = std::erase_if(s_zNegCache, [guid](const auto& kv) { return kv.second.guid == guid; })
		+ std::erase_if(s_zAbortBackoff, [guid](const auto& kv) { return kv.second.guid == guid; });
	std::erase_if(s_zStallMemory, [guid](const auto& kv) { return kv.second.guid == guid; }); // #310: level-gated searches
	// Gated rooms the change opens (rising) or closes (falling) for this bot.
	uint32_t opened = 0, closed = 0;
	for (uint32_t r = 1; r < levelGate_.roomReq.size(); ++r) {
		const uint32_t req = levelGate_.roomReq[r];
		if (req > was && req <= now) {
			++opened;
		} else if (req > now && req <= was) {
			++closed;
		}
	}
	// Falling: a leg, hop or floor change planned at the higher level may run through a level door this
	// bot no longer passes (level_door.lua itself admits every bot), so it is planned again.
	if (now < was) {
		// Read before resetFloorChange, which drops the hop and the leg.
		const bool planned = s_plannerLeg.count(guid) > 0 || s_zLegPlan.count(guid) > 0 || s_plannedHop.count(guid) > 0;
		if (bot.fcState != FloorChangeState::NONE) {
			resetFloorChange(bot);
		}
		if (planned) {
			plannerReplan(bot, bot.getPlayer());
		}
		s_plannedFc.erase(guid);
	}
	castLog(bot, fmt::format("LEVEL: {} -> {} ({}): gates re-read, {} gated room(s) opened, {} closed", was, now, site, opened, closed));
	if (s_levelSyncChanges <= 200 || s_levelSyncChanges % 100 == 0) {
		botlog::debug("[LEVEL_SYNC] bot='{}' level {} -> {} site={} roomsOpened={} roomsClosed={} droppedHops={} droppedNegPlans={} "
			"state={} total={}",
			bot.name, was, now, site, opened, closed, hops, neg, botStateName(bot.state), s_levelSyncChanges);
	}
	return true;
}

bool BotEngine::zPlanFullRoute(const Position& from, const Position& target, std::vector<botnav::ZRouteHop>& hops, bool forceGraph, uint32_t forGuid) {
	lastZPlanResult_ = ZPlanResult::NOT_READY;
	lastZPlanBackoffArmed_ = false;
	lastZPlanGateRefused_ = false;
	lastZPlanCleanFail_ = false; // #389 round 4: set only by a verdict that holds for every bot (below)
	lastZPlanCapHit_ = false;    // #389 round 5: the search ran out of settles (below)
	lastZPlanStalled_ = false;   // #310: an abort / backoff of a pair whose search cannot change (below)
	if (!zGraphReady_ || zGraph_.empty()) {
		return false;
	}
	botnav::ZPlanParams pp;
	pp.legMax = Z_LEG_MAX;
	pp.maxHops = Z_MAX_HOPS;
	if (zPlanMaxExpansionsOverride_ > 0) {
		pp.maxExpansions = zPlanMaxExpansionsOverride_; // #389 round 5: town-pick searches (townPickJobTick)
	}
	// Optimistic leg model: Chebyshev distance. The runtime FC machine's A*
	// validates each leg; failures feed back via the portal blacklist.
	//
	// forceGraph: the caller has ALREADY proven the direct from->target leg unwalkable (its
	// same-floor A* failed), so report exactly that pair as unreachable. planZRoute then falls
	// through to the portal graph instead of answering "no hop needed", which is what lets a
	// bot route z6 -> z7 -> z6 around an obstruction it cannot walk through on one floor.
	// Only the direct pair is poisoned; portal-to-portal legs keep the optimistic estimate.
	// Reachability-aware leg model. The old version returned 10*Chebyshev unconditionally, so
	// every leg looked walkable and the planner picked whichever portal was physically nearest —
	// proven wrong live: from the Thais temple it chose stairs 7 tiles away whose landing sits 65
	// tiles from the boat in a DISCONNECTED part of z=6, over the ladder 48 tiles away that the
	// authored city route uses and that actually connects.
	//
	// Cost VALUES are unchanged (10*Chebyshev) for reachable legs — only the reachability GATE
	// is new, so Dijkstra's cost scale and route preferences are otherwise identical.
	//
	//   interior portal->portal : O(1) precomputed component equality (build-time flood fill)
	//   the two END legs       : one bounded local BFS each, lazily computed and memoized
	//   unlabelled anchor      : ad-hoc bounded BFS — never a silent "assume reachable"
	// Both end-leg floods go through the SHARED cache: a flood depends only on (origin, map), not
	// on which bot asked, so the first bot to leave a temple pays the ~30ms and every bot after it
	// reuses the result. The ad-hoc unlabelled-anchor flood below now shares the SAME cache: its
	// origins are portal positions, i.e. fixed graph nodes, not the one-off origins once claimed.
	// ---- Tier 3-5 tick deadline (see Z_PLAN_TICK_BUDGET_MS) ----
	// Checked BEFORE the negative-cache probe so a deferral never touches the cache, and before
	// the floods so it costs nothing. A DEFER is emphatically NOT a failure: it must not record a
	// negative (the pair may be perfectly reachable), must not count as a plan failure, and must
	// not blacklist anything. Callers fall back to the same path they already take when no graph
	// route exists -- a well-exercised route that keeps the bot moving -- and the plan is
	// attempted again next tick.
	//
	// forGuid == 0 is an admin/debug call (/cavebot zplan, route): never deferred, because an
	// operator waiting on a command is not tier 3-5 work.
	// BOT_TEST_HARNESS: `path planner=zplan` for a WATCHED bot (forGuid==0 = admin call, never
	// recorded). result: ok | fail | fail-cached (negative cache) | deferred (tick budget, never
	// started) | abort (mid-search deadline). deferred/abort are NOT failures — see below.
	BotCostScope costScope(BCB_ZPLAN); // #395: only inside processBot (admin / town-pick jobs record nothing)
	BotAudPathScope audPath((forGuid != 0 && audOn(AUD_PATH)) ? auditBotByGuid(forGuid) : nullptr, "zplan", from,
		target, 0);
	if (forGuid != 0 && s_tickBodyStartMs > 0
	    && botMonoMs() - s_tickBodyStartMs > Z_PLAN_TICK_BUDGET_MS) {
		audPath.result("deferred");
		lastZPlanResult_ = ZPlanResult::DEFERRED;
		s_zPlanDeferrals++;
		s_zStat60sShortcut++;
		auto& st = s_zPlanDeferStreak[forGuid];
		st.count++;
		st.lastMs = OTSYS_TIME();
		if (st.count > s_zPlanDeferWorstStreak) {
			s_zPlanDeferWorstStreak = st.count;
			s_zPlanDeferWorstGuid = forGuid;
		}
		return false;
	}
	if (forGuid != 0) {
		// Got through the gate: this bot is not being starved.
		s_zPlanDeferStreak.erase(forGuid);
	}

	// #344: level doors. The graph, components and oracle are the every-door-open view, so they
	// connect through level doors; this is the per-bot half. A target in a room gated above the bot's
	// level (and not the room it is in) is refused outright: before this the planner handed such a
	// bot floor hops behind the door and it retried them until the 240 s stale-target guard.
	lastZPlanGateRefused_ = false;
	uint32_t gateLevel = 0, gateFromRoom = 0;
	const std::vector<GateRefusedHop>* gateHops = nullptr;
	if (forGuid != 0) {
		if (const BotState* gb = getBotState(forGuid)) {
			gateLevel = gb->cachedLevel;
		}
		if (gateLevel > 0 && levelGate_.gatedRooms > 0) {
			gateFromRoom = levelGateRoomOf(from);
			const uint32_t toRoom = levelGateRoomOf(target);
			if (levelGate_.refuses(gateLevel, gateFromRoom, toRoom)) {
				++s_doorGateTargetRefused;
				lastZPlanGateRefused_ = true;
				const int64_t now = OTSYS_TIME();
				if (now - s_doorGateTargetLogMs >= 30000) {
					s_doorGateTargetLogMs = now;
					const auto& door = levelGate_.roomDoor[toRoom];
					botlog::debug("[DOOR_GATE] refused target ({},{},{})->({},{},{}) guid={} level={}: room {} needs level {} "
						"(door ({},{},{})) targets={} hops={} repeatHops={}",
						from.x, from.y, from.z, target.x, target.y, target.z, forGuid, gateLevel, toRoom, levelGate_.reqOf(toRoom),
						door.x, door.y, door.z, s_doorGateTargetRefused, s_doorGateHopRefused, s_doorGateRepeatHops);
				}
				audPath.result("fail-levelgate");
				lastZPlanResult_ = ZPlanResult::FAIL;
				return false;
			}
		}
		if (gateLevel > 0) {
			if (auto gh = s_gateRefusedHops.find(forGuid); gh != s_gateRefusedHops.end() && !gh->second.empty()) {
				gateHops = &gh->second;
			}
		}
	}
	const int64_t gateNowMs = OTSYS_TIME();
	uint32_t gateExclusions = 0;
	// The same for every bot: nobody passes through a house the trip does not start or end in. Walking legs refuse
	// houses already; a ladder in somebody's cellar used to be picked as a stepping stone between two long legs, and
	// the bot ended up in that cellar.
	const uint32_t tripFromHouse = zHouseIdAt(from.x, from.y, from.z);
	const uint32_t tripToHouse = zHouseIdAt(target.x, target.y, target.z);
	auto houseExcluded = [&](const botnav::ZPortal& p) -> bool {
		const auto& all = zGraph_.portals();
		if (all.empty() || &p < all.data() || &p >= all.data() + all.size()) {
			return false;
		}
		const size_t pi = static_cast<size_t>(&p - all.data());
		const uint32_t house = pi < zPortalHouse_.size() ? zPortalHouse_[pi] : 0;
		return house != 0 && house != tripFromHouse && house != tripToHouse;
	};
	// Per bot, so a plan that fails because of it is recorded per bot (below), never globally.
	auto gateExcluded = [&](const botnav::ZPortal& p) -> bool {
		if (gateLevel == 0) {
			return false;
		}
		if (gateLevel < levelGatePortalMaxReq_) {
			// O(1): the kernels hand out references into zGraph_'s own vector, so the index is the
			// offset; anything else falls back to the hash lookup.
			const auto& all = zGraph_.portals();
			uint32_t room = 0;
			if (!all.empty() && &p >= all.data() && &p < all.data() + all.size()) {
				const size_t pi = static_cast<size_t>(&p - all.data());
				room = pi < levelGatePortalRoom_.size() ? levelGatePortalRoom_[pi] : 0;
			} else if (auto it = levelGate_.portalRoom.find(botnav::lgKey(p.pos.x, p.pos.y, p.pos.z)); it != levelGate_.portalRoom.end()) {
				room = it->second;
			}
			if (room != 0 && levelGate_.refuses(gateLevel, gateFromRoom, room)) {
				++gateExclusions;
				++s_doorGatePortalExcl;
				return true;
			}
		}
		if (gateHops) {
			const uint64_t k = botTileKey(p.pos);
			for (const auto& h : *gateHops) {
				if (h.portalKey == k && h.expiry > gateNowMs && h.from.z == from.z
				    && std::max(std::abs(static_cast<int32_t>(h.from.x) - static_cast<int32_t>(from.x)),
				                std::abs(static_cast<int32_t>(h.from.y) - static_cast<int32_t>(from.y))) <= DOOR_GATE_HOP_RADIUS) {
					++gateExclusions;
					return true;
				}
			}
		}
		return false;
	};

	// Negative-cache probe. Must sit BEFORE the LocalReach constructions below -- those are the
	// floods whose cost we are avoiding.
	const uint64_t negSrc = zNegSrcKey(from);
	const uint64_t negTgt = botTileKey(target);
	const uint64_t negHash = zNegHash(negSrc, negTgt, forceGraph);
	// Two entries can answer this plan: a global verdict, and a per-bot one recorded while this
	// bot's justUsed guard was active. Probe both -- checking only the global hash would make
	// every per-bot entry write-only.
	const uint64_t negHashBot = forGuid ? (negHash ^ (forGuid * 0x9e3779b1ull)) : negHash;
	const int64_t negNow = OTSYS_TIME();
	for (const uint64_t probe : { negHash, negHashBot }) {
		if (zPlanBenchNoNeg_) {
			break; // /cavebot zbench: measure the search, not the cached verdict
		}
		auto it = s_zNegCache.find(probe);
		if (it == s_zNegCache.end()) {
			continue;
		}
		{
		const ZNegEntry& e = it->second;
		if (e.expiresAt <= negNow) {
			s_zNegCache.erase(it);
		} else if (e.srcKey == negSrc && e.tgtKey == negTgt && e.forceGraph == forceGraph
		           && (e.guid == 0 || e.guid == forGuid)) {
			// Verified match, not just a hash hit -- a collision must never strand a bot.
			audPath.result("fail-cached");
			lastZPlanResult_ = ZPlanResult::FAIL_CACHED;
			s_zNegHits++;
			s_zStat60sShortcut++;
			if (negNow - s_zNegLastLogMs > 30000) {
				s_zNegLastLogMs = negNow;
				botlog::debug("[ZPLAN_NEGCACHE] {} suppressed re-plans, {} entries "
					"(latest ({},{},{})->({},{},{}))",
					s_zNegHits, s_zNegCache.size(), from.x, from.y, from.z,
					target.x, target.y, target.z);
			}
			return false;
			}
		}
	}

	// Aborted-plan backoff probe (#116). After the negative cache (a recorded "unreachable" is the
	// stronger answer) and before the floods it exists to avoid. Admin calls (forGuid == 0) run
	// without a deadline, so they can never abort and are never backed off.
	if (forGuid != 0) {
		for (const uint64_t abKey : { negHash, negHashBot }) {
		auto ab = s_zAbortBackoff.find(abKey);
		if (ab != s_zAbortBackoff.end()) {
			const ZAbortEntry& e = ab->second;
			if (e.srcKey != negSrc || e.tgtKey != negTgt || e.forceGraph != forceGraph
			    || (e.guid != 0 && e.guid != forGuid)) {
				// Hash collision, or another bot's private entry: not ours. Plan normally.
			} else if (negNow - e.lastAbortMs > Z_ABORT_FORGET_MS) {
				s_zAbortBackoff.erase(ab);
			} else if (negNow < e.retryAtMs) {
				audPath.result("backoff");
				lastZPlanResult_ = ZPlanResult::BACKOFF;
				lastZPlanStalled_ = e.stalled; // #310
				s_zAbortBackoffHits++;
				s_zStat60sShortcut++;
				if (negNow - s_zAbortBackoffLastLogMs > 30000) {
					s_zAbortBackoffLastLogMs = negNow;
					botlog::debug("[ZPLAN_BACKOFF] {} re-plans suppressed, {} pair(s) backing off "
						"(latest ({},{},{})->({},{},{}) streak={} retry in {}ms)",
						s_zAbortBackoffHits, s_zAbortBackoff.size(), from.x, from.y, from.z,
						target.x, target.y, target.z, e.streak, e.retryAtMs - negNow);
				}
				return false;
			}
		}
		} // for abKey
	}
	// #138 C': provably unreachable pairs are answered before any flood or search. Negative-only: a
	// "maybe" falls through to the real planner. Not a deferral but a real FAIL (callers may blacklist
	// or give up exactly as after a failed search), which is why the oracle must never err towards
	// "unreachable" -- `/cavebot zoracle` checks that falseUnreachable stays 0.
	if (!zOracleOff_ && zOracleVerdict(from, target) == 2) {
		audPath.result("fail-oracle");
		lastZPlanResult_ = ZPlanResult::FAIL;
		lastZPlanCleanFail_ = true; // proven from this very tile, for any bot
		s_zOracleUnreach++;
		s_zStat60sShortcut++;
		s_zStat60sOracle++;
		return false;
	}
	// New floods this attempt computes (cache misses) = progress a retry will reuse. See below.
	const uint64_t reachMissesBefore = zReachMisses_;
	// #135: cost split of this search (see ZPlanCost).
	const auto costT0 = std::chrono::steady_clock::now();
	const uint64_t floodUs0 = s_zFloodUsTotal, floods0 = s_zFloodCountTotal, floodCells0 = s_zFloodCellsTotal;
	ZPlanCost planCost;

	StepReach startReach(from, Z_LEG_MAX, Z_END_LEG_BUDGET, &zReachCache_, &zReachHits_,
	                     &zReachMisses_, Z_REACH_TTL_MS, Z_REACH_CACHE_MAX);
	StepReach targetReach(target, Z_LEG_MAX, Z_END_LEG_BUDGET, &zReachCache_, &zReachHits_,
	                      &zReachMisses_, Z_REACH_TTL_MS, Z_REACH_CACHE_MAX);
	// Declared before legCost so the leg pricer can honour the deadline too (#116). planZRoute
	// checks its deadline only between batches of 64 settles, and one settle can price several
	// unlabelled portals, each a fresh flood of up to Z_END_LEG_BUDGET cells -- which is how a
	// 15 ms budget produced 84 ms aborts (and, before the search deadline existed, 3284 ms). The
	// leg pricer's cut is a backstop at search budget + Z_PLAN_LEG_EXTRA_BUDGET_MS (35 ms total;
	// see the constant for the worst case). The verdict a timed-out leg returns (-1) never
	// escapes: planAborted is set, and every consumer below treats an aborted search as "no answer".
	bool planAborted = false;
	ZPlanCost legCostStats; // only the leg* branch fields are used
	int64_t legDeadlineMs = 0; // 0 = no deadline (admin calls); set with pp.deadlineMonoMs below
	auto legCost = [&, forceGraph](const Position& a, const Position& b) -> int32_t {
		if (legDeadlineMs != 0 && (planAborted || botnav::zSteadyMs() > legDeadlineMs)) {
			planAborted = true;
			return -1;
		}
		if (forceGraph && a == from && b == target) {
			return -1;
		}
		// Force-placed landings must be judged on their OWN tile. Everything below
		// (component labels, LocalReach) falls back to an 8-neighbour lookup when a tile has no
		// direct label — fine for a stair you stand beside, wrong for an unvalidated landing,
		// which would be called reachable purely because something next to it is.
		if (!zForcedLandings_.empty()) {
			if (zForcedLandings_.count(botTileKey(a)) && !zFloodPassableAt(a.x, a.y, a.z)) {
				return -1;
			}
			if (zForcedLandings_.count(botTileKey(b)) && !zFloodPassableAt(b.x, b.y, b.z)) {
				return -1;
			}
		}
		// Single exit point so the trace can name the branch that priced this leg.
		const char* why = "?";
		int32_t cost = -1;
		if (a == from) {
			why = "startReach";
			legCostStats.legStart++;
			const int32_t st = startReach.steps(b); // #139 D-real: walk steps, not Chebyshev
			cost = st >= 0 ? 10 * st : -1;
		} else if (b == target) {
			why = "targetReach";
			legCostStats.legTarget++;
			const int32_t st = targetReach.steps(a);
			cost = st >= 0 ? 10 * st : -1;
		} else {
			auto ca = zPortalComponent_.find(botTileKey(a));
			auto cb = zPortalComponent_.find(botTileKey(b));
			if (ca != zPortalComponent_.end() && cb != zPortalComponent_.end()) {
				legCostStats.legComp++;
				why = ca->second == cb->second ? "component=" : "component!=";
				cost = -1;
				if (ca->second == cb->second) {
					// #139 D-real: the same steps the adjacency kernel uses (table, else one flood).
					int32_t st = zInteriorStepsLookup(a, b);
					if (st == -2) {
						StepReach r(a, Z_LEG_MAX, Z_END_LEG_BUDGET, &zReachCache_, &zReachHits_, &zReachMisses_, Z_REACH_TTL_MS,
							Z_REACH_CACHE_MAX);
						st = r.steps(b);
					}
					cost = zStepsCost(st >= 0 ? static_cast<uint16_t>(st) : uint16_t(0xFFFF), botnav::zCheb(a, b));
				}
			} else {
				why = ca == zPortalComponent_.end() && cb == zPortalComponent_.end()
					? "adhoc(a,b unlabelled)"
					: (ca == zPortalComponent_.end() ? "adhoc(a unlabelled)" : "adhoc(b unlabelled)");
				// Shared cache, NOT a private flood. The old comment called these origins
				// "one-off" and that is simply wrong: `a` is a PORTAL POSITION, a fixed node in
				// the graph, which recurs in every plan that touches this region. Flooding it
				// fresh each time was the dominant cost of the whole planner.
				//
				// Measured over 20h: slow plans were 69% SUCCESSES, not failures, and hops=2 had
				// the worst mean (937ms) despite only 19 events. Both follow from this line --
				// planZRoute is plain Dijkstra with a 4096-portal settle budget, so a deeper goal
				// settles more portals, and every unlabelled one paid its own up-to-30k-cell
				// flood. The budget caps expansions, never the cost per expansion.
				legCostStats.legAdhoc++;
				StepReach adhoc(a, Z_LEG_MAX, Z_END_LEG_BUDGET, &zReachCache_, &zReachHits_,
				                &zReachMisses_, Z_REACH_TTL_MS, Z_REACH_CACHE_MAX);
				const int32_t st = adhoc.steps(b);
				cost = st >= 0 ? 10 * st : -1;
			}
		}
		if (zPlanTrace_) {
			// Enough context to tell a component MISMATCH from a MISSING label: a portal tile that
			// is not itself flood-passable (every STAIRS/HOLE tile) got its component id from
			// zLabelOf's 8-neighbour fallback, which picks the first labelled neighbour in a fixed
			// order and can therefore borrow a DISCONNECTED pocket's id.
			auto ca = zPortalComponent_.find(botTileKey(a));
			auto cb = zPortalComponent_.find(botTileKey(b));
			botlog::debug(
				"[ZLEGCOST] ({},{},{})->({},{},{}) cheb={} cost={} via {} | a:comp={} pass={} forced={} bl={}"
				" | b:comp={} pass={} forced={} bl={}",
				a.x, a.y, a.z, b.x, b.y, b.z, botnav::zCheb(a, b), cost, why,
				ca == zPortalComponent_.end() ? -1 : static_cast<int64_t>(ca->second),
				zFloodPassableAt(a.x, a.y, a.z) ? "Y" : "N",
				zForcedLandings_.count(botTileKey(a)) ? "Y" : "N",
				zPortalBlacklisted(a) ? "Y" : "N",
				cb == zPortalComponent_.end() ? -1 : static_cast<int64_t>(cb->second),
				zFloodPassableAt(b.x, b.y, b.z) ? "Y" : "N",
				zForcedLandings_.count(botTileKey(b)) ? "Y" : "N",
				zPortalBlacklisted(b) ? "Y" : "N");
		}
		return cost;
	};
	// Loop guard: never re-take the portal this bot just came through. Without it the
	// optimistic leg model happily plans "go back down the stairs you just climbed", and the
	// bot ping-pongs across one staircase forever.
	uint64_t justUsed = 0;
	int64_t justUsedExpiry = 0;   // when the per-bot guard lapses; caps the per-bot negative below
	if (forGuid != 0) {
		auto lu = s_zLastPortalUsed.find(forGuid);
		if (lu != s_zLastPortalUsed.end()) {
			if (OTSYS_TIME() < lu->second.second) {
				justUsed = lu->second.first;
				justUsedExpiry = lu->second.second;
			} else {
				s_zLastPortalUsed.erase(lu);
			}
		}
	}
	// Count how many portals pass 1 actually rejected FOR BEING BLACKLISTED. If that is zero, the
	// blacklist-free retry below is bit-identical to this pass and is guaranteed to fail too --
	// and on a failing plan that retry re-prices every unlabelled portal, each of which pays a
	// fresh uncached flood. Exact test, not a heuristic: skipping only when nothing was excluded
	// cannot change any outcome.
	uint32_t blacklistExclusions = 0;
	// #224: an admin job slice ignores the blacklist (see zAdminPlanSlice), so a resumed search
	// never sees it change under it and both kernels of a parity pair price the same graph.
	const bool useBlacklist = !zAdminSliceMode_;
	auto exclude = [this, justUsed, useBlacklist, &blacklistExclusions, &gateExcluded, &houseExcluded](const botnav::ZPortal& p) {
		if (justUsed != 0 && botTileKey(p.pos) == justUsed) {
			return true;
		}
		if (gateExcluded(p) || houseExcluded(p)) {
			return true;
		}
		if (useBlacklist && !s_zPortalBlacklist.empty() && zPortalBlacklisted(p.pos)) {
			blacklistExclusions++;
			return true;
		}
		return false;
	};
	const int64_t planStart = botMonoMs();
	// Mid-search deadline. The entry gate above stops a plan from STARTING late; this stops one
	// already running from holding the tick, which the entry gate provably cannot do -- measured
	// live: a plan that began under the entry budget then ran 3284ms.
	//
	// An abort is not a failure. It leaves outAborted set, and everything below that records a
	// verdict (both negative caches) or counts a failure is skipped, because the pair may be
	// perfectly routable and we simply ran out of time. The floods it did compute stay in
	// zReachCache_, so a retry can resume where it stopped -- unless the search outgrew the reach
	// cache, which is what the abort backoff below exists for (#116).
	if (forGuid != 0) {
		pp.deadlineMonoMs = botnav::zSteadyMs() + Z_PLAN_SEARCH_BUDGET_MS;
		pp.outAborted = &planAborted;
		// The leg pricer's own cut is a BACKSTOP against the multi-flood runaway, set past the
		// search budget (#116 review): the settle-cadence check above stays the main cut.
		legDeadlineMs = pp.deadlineMonoMs + Z_PLAN_LEG_EXTRA_BUDGET_MS;
	}
	uint32_t settles1 = 0, legCalls1 = 0, settles2 = 0, legCalls2 = 0;
	pp.outExpansions = &settles1;
	pp.outLegCalls = &legCalls1;
	// #139 D0: the precomputed-adjacency kernel (bit-identical routes; see bot_zcore.hpp). The legCost
	// trace (`zplan -v`) needs every leg priced through legCost, so it keeps the reference kernel.
	const bool useAdj = zPlanUseAdj_ && zAdj_.built() && !zPlanTrace_;
	// #224: an admin job slice (forGuid 0) stops at its slice deadline and both kernels save their
	// search to resume it next slice. No leg-pricer cut (legDeadlineMs stays 0): a leg priced -1 for
	// lack of time would poison the saved search.
	if (zAdminSliceMode_ && forGuid == 0) {
		pp.deadlineMonoMs = zAdminDeadlineMs_;
		pp.outAborted = &planAborted;
		// #389 round 5: a town-pick search slices with its own state (zSliceResume_/zSliceScratch_), so it
		// never touches an admin job's saved search.
		pp.resume = zSliceResume_ != nullptr ? zSliceResume_ : &zAdminResume_;
	}
	botnav::ZPlanScratch& scratch = zAdminSliceMode_ ? (zSliceScratch_ != nullptr ? *zSliceScratch_ : zAdminScratch_) : zScratch_;
	uint32_t interiorCalls = 0;
	auto interiorCost = [&](uint32_t i, uint32_t j, uint32_t e) -> int32_t {
		// legCost's deadline backstop, amortised: one clock read per 32 interior legs.
		if (legDeadlineMs != 0 && (planAborted || ((++interiorCalls & 31u) == 0 && botnav::zSteadyMs() > legDeadlineMs))) {
			planAborted = true;
			return -1;
		}
		const Position& a = zGraph_.at(i).landing;
		const Position& b = zGraph_.at(j).pos;
		// legCost's force-placed-landing guard: judged on the tile itself, live.
		if ((zAdjLandingForced_[i] && !zFloodPassableAt(a.x, a.y, a.z))
		    || (zAdjPosForced_[j] && !zFloodPassableAt(b.x, b.y, b.z))) {
			return -1;
		}
		legCostStats.legComp++;
		// #139 D-real: the precomputed walk steps of this entry.
		return e < zAdjSteps_.size() ? zStepsCost(zAdjSteps_[e], botnav::zCheb(a, b)) : 10 * botnav::zCheb(a, b);
	};
	auto runKernel = [&](std::vector<botnav::ZRouteHop>& out, auto&& excl) {
		return useAdj ? botnav::planZRouteAdj(zGraph_, zAdj_, scratch, from, target, out, pp, legCost, interiorCost, excl)
		              : botnav::planZRoute(zGraph_, from, target, out, pp, legCost, excl);
	};
	bool ok = runKernel(hops, exclude);
	pp.outExpansions = &settles2;
	pp.outLegCalls = &legCalls2;
	if (ok) {
		// A route found from legs priced before the deadline is a real route even if the leg
		// pricer timed out on some OTHER branch; keep it.
		planAborted = false;
	}
	// A blacklisted portal must never make an otherwise-viable route UNPLANNABLE. Many routes are
	// a unique chain of portals (proven live: (32345,32265,5)->(32350,32225,5) is the only way
	// between two pockets of z=5, via z6->z7->z6), so excluding one link does not steer the bot
	// around it — it deletes the only route and the bot gives up entirely for Z_BLACKLIST_MS.
	//
	// So: on failure, retry once WITHOUT the blacklist. Trying a portal that failed before beats
	// doing nothing, and a blacklist entry is often spurious anyway (see the retry gating at the
	// blacklist call sites). The justUsed anti-ping-pong guard is deliberately KEPT on both passes
	// — it is a different, tick-scoped signal ("this bot just came through here"), and it is what
	// prevents the z6<->z7 same-staircase oscillation that caused the earlier revert. Lifting only
	// the blacklist half therefore cannot resurrect that bug.
	if (!ok && !planAborted && !s_zPortalBlacklist.empty() && blacklistExclusions > 0) {
		auto excludeJustUsedOnly = [justUsed, &gateExcluded, &houseExcluded](const botnav::ZPortal& p) {
			return (justUsed != 0 && botTileKey(p.pos) == justUsed) || gateExcluded(p) || houseExcluded(p); // #344: never lift the level gate
		};
		std::vector<botnav::ZRouteHop> hops2;
		if (runKernel(hops2, excludeJustUsedOnly)) {
			hops = std::move(hops2);
			ok = true;
			planAborted = false; // see the note after the first pass
			botlog::debug("[ZPLAN_RECOVER] ({},{},{})->({},{},{}) routable only after ignoring {} "
			                "blacklisted portal(s)",
			                from.x, from.y, from.z, target.x, target.y, target.z,
			                s_zPortalBlacklist.size());
		}
	}
	// Aborted-plan backoff bookkeeping (#116). Any COMPLETED attempt (ok, or a genuine fail that
	// the negative cache below records) clears the pair's streak; an abort extends it.
	if (forGuid != 0) {
		const bool personalAb = justUsed != 0 || gateExclusions > 0; // #344: a level-gated search is per bot
		const uint64_t abKey = personalAb ? negHashBot : negHash;
		const uint32_t abGuid = personalAb ? forGuid : 0;
		if (planAborted) {
			const int64_t nowMs = OTSYS_TIME();
			if (s_zAbortBackoff.size() >= Z_ABORT_CACHE_MAX) {
				std::erase_if(s_zAbortBackoff, [nowMs](const auto& kv) {
					return nowMs - kv.second.lastAbortMs > Z_ABORT_FORGET_MS;
				});
				if (s_zAbortBackoff.size() >= Z_ABORT_CACHE_MAX) {
					s_zAbortBackoff.clear(); // miss-cost structure only: losing it costs one search
				}
			}
			auto& e = s_zAbortBackoff[abKey];
			if (e.srcKey != negSrc || e.tgtKey != negTgt || e.forceGraph != forceGraph || e.guid != abGuid
			    || nowMs - e.lastAbortMs > Z_ABORT_FORGET_MS) {
				e = ZAbortEntry { negSrc, negTgt, forceGraph, 0, 0, 0, abGuid, 0 };
			}
			e.streak++;
			e.lastAbortMs = nowMs;
			const bool cacheProgress = zReachMisses_ > reachMissesBefore;
			// #310: this exact pair stalled before (see ZStallEntry): its free retry would repeat a search
			// that already ran out of time over warm floods. Only an abort is affected -- this attempt ran.
			const bool remembered = zStallFind(from, negTgt, forceGraph, abGuid, nowMs) != nullptr;
			if (!remembered && (e.streak == 1 || (cacheProgress && e.streak <= Z_ABORT_FREE_RETRIES))) {
				e.retryAtMs = 0; // free retry: the floods this attempt cached make the next one cheap
				e.stalled = false;
			} else {
				// 2,4,8,16,32,60 s from the first ARMED backoff, whatever streak armed it.
				e.armedCount++;
				const uint32_t shift = std::min<uint32_t>(e.armedCount - 1, 5);
				const int64_t waitMs = std::min(Z_ABORT_BACKOFF_BASE_MS << shift, Z_ABORT_BACKOFF_MAX_MS);
				e.retryAtMs = nowMs + waitMs;
				// #310: armed because the search cannot change -- not because a run of still-progressing
				// cold aborts reached Z_ABORT_FREE_RETRIES (that retry may finish and keeps its wait).
				e.stalled = remembered || !cacheProgress;
				lastZPlanStalled_ = e.stalled;
				lastZPlanBackoffArmed_ = true;
				s_zStat60sArmed++;
				if (remembered) {
					s_zStat60sStallMem++;
				}
				if (!cacheProgress) {
					if (s_zStallMemory.size() >= Z_STALL_MEMORY_MAX) {
						std::erase_if(s_zStallMemory, [nowMs](const auto& kv) { return kv.second.untilMs <= nowMs; });
						if (s_zStallMemory.size() >= Z_STALL_MEMORY_MAX) {
							s_zStallMemory.clear(); // miss-cost structure only: losing it costs one free retry
						}
					}
					s_zStallMemory[zStallKey(from, negTgt, forceGraph, abGuid)] =
						ZStallEntry { from, negTgt, forceGraph, abGuid, nowMs + Z_STALL_MEMORY_MS };
				}
				botlog::debug("[ZPLAN_BACKOFF] armed ({},{},{})->({},{},{}) streak={} progress={} "
					"next attempt in {}ms guid={}{} stalled={}{}",
					from.x, from.y, from.z, target.x, target.y, target.z, e.streak, cacheProgress ? 1 : 0,
					waitMs, forGuid, abGuid != 0 ? " (per-bot: justUsed)" : "", e.stalled ? 1 : 0,
					remembered ? " (remembered)" : "");
			}
		} else {
			if (!s_zAbortBackoff.empty()) {
				for (const uint64_t k : { negHash, negHashBot }) {
					if (auto ab = s_zAbortBackoff.find(k); ab != s_zAbortBackoff.end()
					    && ab->second.srcKey == negSrc && ab->second.tgtKey == negTgt
					    && ab->second.forceGraph == forceGraph
					    && (ab->second.guid == 0 || ab->second.guid == forGuid)) {
						s_zAbortBackoff.erase(ab);
					}
				}
			}
			// #310: a completed attempt forgets the stalled pair. `stallOk` counts the ones that found a
			// route: each is a plan the memory judged unable to finish in a slice -- it must stay ~0.
			if (!s_zStallMemory.empty()) {
				for (const uint32_t g : { 0u, forGuid }) {
					if (zStallFind(from, negTgt, forceGraph, g, OTSYS_TIME()) != nullptr) {
						s_zStallMemory.erase(zStallKey(from, negTgt, forceGraph, g));
						if (ok) {
							s_zStat60sStallOk++;
							botlog::debug("[ZPLAN_BACKOFF] stalled pair planned ({},{},{})->({},{},{}) hops={} guid={}",
								from.x, from.y, from.z, target.x, target.y, target.z, hops.size(), forGuid);
						}
						break;
					}
				}
			}
		}
	}
	// Record a confirmed-unreachable pair so the next tick does not pay for the same discovery.
	//
	// Gated on justUsed == 0: that guard is per-BOT and expires (Z_LAST_PORTAL_GUARD_MS), so a
	// failure caused by it is personal and temporary to this bot. Caching it globally would
	// strand every other bot heading to the same destination -- the one way this optimisation
	// could turn into a stuck-bot bug.
	//
	// By this point the blacklist-free pass has either run and failed, or been proven redundant,
	// so the verdict does not depend on blacklist state and needs no invalidation when it expires.
	// justUsed != 0 blocks the GLOBAL insert above for a sound reason, but on its own it left the
	// commonest spin uncached: s_zLastPortalUsed is re-stamped for 60s on every SUCCESSFUL planned
	// hop, so a bot making intermittent progress -- hop succeeds, next plan fails, repeat -- is
	// permanently inside a fresh guard window and never qualifies. Live evidence: one pair,
	// (32227,31150,7)->(32214,31134,8), replanned 43 times in an hour at ~550ms each, never cached.
	//
	// So record it PER BOT instead, and cap the entry at the guard's own expiry. The negative then
	// cannot outlive the transient condition that produced it: the moment the guard lapses the
	// plan is allowed again, and if it still fails with justUsed == 0 it becomes a global entry.
	// This is also the cross-walk throttle the goTo path never had -- bot_nav.cpp's caller never
	// increments s_fcConsecutiveFailures, so nothing bounded its re-planning before.
	// #344: a search that excluded portals for this bot's level (gateExclusions) is personal too: a
	// global entry would refuse the same pair to a bot that can pass the door.
	if (!ok && !planAborted && forGuid != 0 && ((justUsed != 0 && justUsedExpiry > 0) || gateExclusions > 0)) {
		const int64_t nowMs = OTSYS_TIME();
		const int64_t expiry = justUsed != 0 ? std::min(nowMs + Z_NEG_TTL_MS, justUsedExpiry) : nowMs + Z_NEG_TTL_MS;
		if (expiry > nowMs) {
			if (s_zNegCache.size() >= Z_NEG_CACHE_MAX) {
				std::erase_if(s_zNegCache, [nowMs](const auto& kv) { return kv.second.expiresAt <= nowMs; });
				if (s_zNegCache.size() >= Z_NEG_CACHE_MAX) {
					s_zNegCache.clear();
				}
			}
			const uint64_t perBotHash = zNegHash(negSrc, negTgt, forceGraph) ^ (forGuid * 0x9e3779b1ull);
			s_zNegCache[perBotHash] = ZNegEntry { negSrc, negTgt, forceGraph, expiry, forGuid };
		}
	}
	if (!ok && !planAborted && justUsed == 0 && gateExclusions == 0 && !zPlanBenchNoNeg_) {
		if (s_zNegCache.size() >= Z_NEG_CACHE_MAX) {
			// Cheap reclaim: drop expired entries first, and if none are expired, clear. This is
			// a miss-cost optimisation, not a correctness structure -- losing it costs one slow
			// plan, so an LRU is not worth the bookkeeping.
			const int64_t nowMs = OTSYS_TIME();
			std::erase_if(s_zNegCache, [nowMs](const auto& kv) { return kv.second.expiresAt <= nowMs; });
			if (s_zNegCache.size() >= Z_NEG_CACHE_MAX) {
				s_zNegCache.clear();
			}
		}
		s_zNegCache[negHash] = ZNegEntry { negSrc, negTgt, forceGraph, OTSYS_TIME() + Z_NEG_TTL_MS, 0 };
	}

	// #389 round 4: a "no" every bot would get -- the search ran out of portals, not out of time, and
	// excluded nothing for this bot (its just-used portal, its level's doors). The same condition as the
	// global negative-cache insert above; a FAIL_CACHED answer never sets it (the cache key is quantized,
	// so its verdict may be a neighbouring tile's).
	// #389 round 5: a search stopped by the settle budget (maxExpansions) has not proven anything either:
	// live, (32944,32483,9) -> Ankrahmun's z8 temple failed at settles=4096 while the street above it
	// routed in 12 hops. Not clean.
	lastZPlanCapHit_ = !ok && !planAborted
		&& (settles1 >= pp.maxExpansions || settles2 >= pp.maxExpansions
		    || (pp.resume != nullptr && pp.resume->expansions >= pp.maxExpansions));
	lastZPlanCleanFail_ = !ok && !planAborted && !lastZPlanCapHit_ && justUsed == 0 && gateExclusions == 0;
	zAdminAborted_ = planAborted;
	if (planAborted && forGuid != 0) {
		s_zPlanDeferrals++;
		auto& st = s_zPlanDeferStreak[forGuid];
		st.count++;
		st.lastMs = OTSYS_TIME();
		if (st.count > s_zPlanDeferWorstStreak) {
			s_zPlanDeferWorstStreak = st.count;
			s_zPlanDeferWorstGuid = forGuid;
		}
	}
	if (ok) {
		audPath.ok("zplan", hops.size());
		lastZPlanResult_ = ZPlanResult::OK;
	} else if (planAborted) {
		audPath.result("abort");
		lastZPlanResult_ = ZPlanResult::ABORTED;
	} else {
		audPath.result("fail");
		lastZPlanResult_ = ZPlanResult::FAIL;
	}
	audPath.expanded = static_cast<int64_t>(startReach.cellsVisited() + targetReach.cellsVisited());
	const int64_t planMs = botMonoMs() - planStart;
	// #135: record the cost split of this search (it ran: every shortcut returned above).
	planCost.totalUs = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now() - costT0).count());
	planCost.floodUs = static_cast<uint32_t>(s_zFloodUsTotal - floodUs0);
	planCost.floods = static_cast<uint32_t>(s_zFloodCountTotal - floods0);
	planCost.floodCells = static_cast<uint32_t>(s_zFloodCellsTotal - floodCells0);
	planCost.settles = settles1 + settles2;
	planCost.legCalls = legCalls1 + legCalls2;
	planCost.legStart = legCostStats.legStart;
	planCost.legTarget = legCostStats.legTarget;
	planCost.legComp = legCostStats.legComp;
	planCost.legAdhoc = legCostStats.legAdhoc;
	planCost.hops = static_cast<uint32_t>(hops.size());
	planCost.result = ok ? "ok" : (planAborted ? "abort" : "fail");
	s_zLastPlanCost = planCost;
	if (forGuid != 0) { // live plans only: /cavebot zbench and zplan must not skew the live figures
		s_zStat60sRuns++;
		(ok ? s_zStat60sOk : (planAborted ? s_zStat60sAbort : s_zStat60sFail))++;
		s_zStat60sLegCalls += planCost.legCalls;
		s_zStat60sSettles += planCost.settles;
		s_zStat60sAdhoc += planCost.legAdhoc;
		s_zStat60sTotalUs += planCost.totalUs;
		s_zStat60sFloodUs += planCost.floodUs;
		s_zStat60sFloods += planCost.floods;
		s_zStat60sUsMax = std::max(s_zStat60sUsMax, planCost.totalUs);
		if (s_zStat60sUs.size() < 4096) {
			s_zStat60sUs.push_back(planCost.totalUs);
		}
	}
	if (planMs >= Z_PLAN_SLOW_MS) {
		// The end-leg floods are the only unbounded-ish cost here; report their actual size so
		// Z_END_LEG_BUDGET can be tuned from evidence rather than guessed at again. #135 adds the
		// split: settles / legs = the graph search's fan-out, floods / floodMs = the leg pricer.
		botlog::slow(planMs, "[ZPLAN_SLOW]{} {}ms ({},{},{})->({},{},{}) hops={} startFlood={} targetFlood={} "
			"settles={} legs={} adhoc={} floods={} floodMs={:.1f}",
			planAborted ? " ABORTED" : "",
			planMs, from.x, from.y, from.z, target.x, target.y, target.z,
			hops.size(), startReach.cellsVisited(), targetReach.cellsVisited(),
			planCost.settles, planCost.legCalls, planCost.legAdhoc, planCost.floods, planCost.floodUs / 1000.0);
	}
	return ok;
}

// #135: the census behind `/cavebot zstat census` (#224: a tick-sliced admin job; ~1-2 s of work on the
// full map, which used to be one dispatcher freeze). It answers the sizing questions the
// nav-precompute steps are gated on:
//   - how many portal endpoints carry no component label, and why (each one costs an ad-hoc flood);
//   - how many (sector, floor) pairs exist (the RAM of any per-cell static layer: bitmap, labels);
//   - the planner's fan-out: portals inside each settle's legMax box (what one settle prices today)
//     versus same-component edges (what a precomputed adjacency would store).
std::string BotEngine::zCensus() {
	if (!zGraphReady_) {
		return "zstat census: portal graph not built";
	}
	struct S {
		int phase = 0;
		uint32_t i = 0;
		uint32_t labelled = 0, unlabelled = 0, unlabelledNoPassable = 0, unlabelledMissingTile = 0;
		std::unordered_map<std::string, uint32_t> unlabelledBy; // "<kind>:<pos|landing>"
		uint32_t sectors = 0, sectorFloors = 0;
		std::vector<uint32_t> boxHits;
		uint64_t boxTotal = 0, sameComp = 0, adhocCand = 0, diffComp = 0;
	};
	auto st = std::make_shared<S>();
	auto job = std::make_unique<ZAdminJob>();
	job->name = "zstat census";
	job->step = [this, st, self = job.get()](int64_t deadlineMs) -> bool {
		S& s = *st;
		const auto& portals = zGraph_.portals();
		auto compOf = [this](const Position& p) -> int64_t {
			auto it = zPortalComponent_.find(botTileKey(p));
			return it == zPortalComponent_.end() ? -1 : static_cast<int64_t>(it->second);
		};
		// ---- unlabelled endpoints ----
		while (s.phase == 0) {
			if ((s.i & 63u) == 0 && s.i != 0 && botnav::zSteadyMs() > deadlineMs) {
				self->progress = fmt::format("endpoints {}/{}", s.i, portals.size());
				return false;
			}
			if (s.i >= portals.size()) {
				s.phase = 1;
				s.i = 0;
				break;
			}
			const auto& p = portals[s.i++];
			for (int end = 0; end < 2; ++end) {
				const Position& e = end == 0 ? p.pos : p.landing;
				if (compOf(e) >= 0) {
					s.labelled++;
					continue;
				}
				s.unlabelled++;
				s.unlabelledBy[fmt::format("{}:{}", botnav::zPortalKindName(p.kind), end == 0 ? "pos" : "landing")]++;
				if (!zCellAt(e.x, e.y, e.z).exists()) {
					s.unlabelledMissingTile++;
				}
				bool anyPassable = zFloodPassableAt(e.x, e.y, e.z);
				for (const auto& d : kNbrOffsets) {
					anyPassable = anyPassable || zFloodPassableAt(e.x + d[0], e.y + d[1], e.z);
				}
				if (!anyPassable) {
					s.unlabelledNoPassable++;
				}
			}
		}
		// ---- present (sector, floor) pairs (~1M sector lookups, sliced) ----
		while (s.phase == 1) {
			constexpr int32_t SWEEP_MIN = 24576, SWEEP_MAX = 40960; // buildZPortalGraph's sweep extent
			constexpr uint32_t PER_AXIS = static_cast<uint32_t>((SWEEP_MAX - SWEEP_MIN) / SECTOR_SIZE);
			if (s.i >= PER_AXIS * PER_AXIS) {
				s.phase = 2;
				s.i = 0;
				s.boxHits.reserve(portals.size());
				break;
			}
			if ((s.i & 1023u) == 0 && botnav::zSteadyMs() > deadlineMs) {
				self->progress = fmt::format("sectors {}/{}", s.i, PER_AXIS * PER_AXIS);
				return false;
			}
			const int32_t sx = SWEEP_MIN + static_cast<int32_t>(s.i / PER_AXIS) * SECTOR_SIZE;
			const int32_t sy = SWEEP_MIN + static_cast<int32_t>(s.i % PER_AXIS) * SECTOR_SIZE;
			s.i++;
			MapSector* sector = g_game().map.getMapSector(static_cast<uint32_t>(sx), static_cast<uint32_t>(sy));
			if (!sector) {
				continue;
			}
			s.sectors++;
			for (uint8_t z = 0; z < MAP_MAX_LAYERS; ++z) {
				if (sector->getFloor(z)) {
					s.sectorFloors++;
				}
			}
		}
		// ---- planner fan-out per settle ----
		while (s.phase == 2) {
			if ((s.i & 7u) == 0 && s.i != 0 && botnav::zSteadyMs() > deadlineMs) {
				self->progress = fmt::format("fan-out {}/{}", s.i, portals.size());
				return false;
			}
			if (s.i >= portals.size()) {
				s.phase = 3;
				break;
			}
			const uint32_t i = s.i++;
			const auto& p = portals[i];
			const int64_t ca = compOf(p.landing);
			uint32_t hits = 0;
			zGraph_.forEachOnFloorNear(p.landing.z, p.landing, Z_LEG_MAX, [&](uint32_t j, const botnav::ZPortal& q) {
				if (j == i) {
					return;
				}
				hits++;
				const int64_t cb = compOf(q.pos);
				if (ca < 0 || cb < 0) {
					s.adhocCand++;
				} else if (ca == cb) {
					s.sameComp++;
				} else {
					s.diffComp++;
				}
			});
			s.boxHits.push_back(hits);
			s.boxTotal += hits;
		}
		auto& boxHits = s.boxHits;
		std::sort(boxHits.begin(), boxHits.end());
		auto pct = [&](double q) -> uint32_t {
			return boxHits.empty() ? 0 : boxHits[std::min(boxHits.size() - 1, static_cast<size_t>(q * boxHits.size()))];
		};
		// ---- reach cache footprint (libstdc++ unordered_set<uint64_t>: 16 B node + ~16 B malloc
		// overhead per cell, plus the bucket array) ----
		uint64_t cacheCells = 0, cacheBytes = 0;
		for (const auto& [key, entry] : zReachCache_) {
			if (entry.first) {
				cacheCells += entry.first->cells;
				cacheBytes += entry.first->bytes();
			}
		}
		const uint32_t labelled = s.labelled, unlabelled = s.unlabelled;
		std::string out = fmt::format(
			"[ZCENSUS] portals={} endpoints={} labelled={} unlabelled={} ({:.1f}%) noPassableIn3x3={} missingTile={}\n",
			portals.size(), labelled + unlabelled, labelled, unlabelled,
			labelled + unlabelled ? 100.0 * unlabelled / (labelled + unlabelled) : 0.0, s.unlabelledNoPassable,
			s.unlabelledMissingTile);
		std::vector<std::pair<std::string, uint32_t>> by(s.unlabelledBy.begin(), s.unlabelledBy.end());
		std::sort(by.begin(), by.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
		out += "[ZCENSUS] unlabelled by kind:end:";
		for (const auto& [k, n] : by) {
			out += fmt::format(" {}={}", k, n);
		}
		out += fmt::format("\n[ZCENSUS] sectors={} sectorFloors={} (1 bit/cell = {:.1f} MB, 1 B/cell = {:.1f} MB)\n",
			s.sectors, s.sectorFloors, s.sectorFloors * 256.0 / 8 / 1048576.0, s.sectorFloors * 256.0 / 1048576.0);
		out += fmt::format("[ZCENSUS] fan-out per settle (portals in the legMax={} box): avg={:.0f} p50={} p90={} p99={} max={} | "
			"sameCompEdges={} ({:.1f} MB at 8 B) diffComp={} adhocCandidates={}\n",
			Z_LEG_MAX, portals.empty() ? 0.0 : static_cast<double>(s.boxTotal) / portals.size(), pct(0.5), pct(0.9), pct(0.99),
			boxHits.empty() ? 0 : boxHits.back(), s.sameComp, s.sameComp * 8.0 / 1048576.0, s.diffComp, s.adhocCand);
		out += fmt::format("[ZCENSUS] reachCache entries={}/{} cells={} approxMB={:.1f} evictions={} hits={} misses={} | "
			"floods computed={} avgCells={:.0f} avgUs={:.0f} usPerCell={:.2f}",
			zReachCache_.size(), Z_REACH_CACHE_MAX, cacheCells, cacheBytes / 1048576.0, s_zReachEvictions, zReachHits_,
			zReachMisses_, s_zFloodCountTotal,
			s_zFloodCountTotal ? static_cast<double>(s_zFloodCellsTotal) / s_zFloodCountTotal : 0.0,
			s_zFloodCountTotal ? static_cast<double>(s_zFloodUsTotal) / s_zFloodCountTotal : 0.0,
			s_zFloodCellsTotal ? static_cast<double>(s_zFloodUsTotal) / s_zFloodCellsTotal : 0.0);
		self->result = std::move(out);
		return true;
	};
	return zJobStart(std::move(job));
}

// #213: the justUsed guard means "the portal this bot just came through", and the per-bot negative
// and backoff entries were recorded under it. After a teleport that history describes a place the bot
// is no longer at, and it actively hurts: the nav213 wave climbed the wrong stair because an operator
// teleport sent the bot back to the temple 36 s after it took (32350,32246,7), so the guard excluded
// the ONLY stair whose landing reaches the target, the plan failed (and was cached as a per-bot
// negative), and the greedy fallback picked the nearest stair into an isolated room. Ping-pong needs
// continuous walking; a jump breaks it. Called from commandResetWalk (operator teleport / goto / pin)
// and from processBot's unexpected-teleport branch when no floor change is in progress.
bool BotEngine::zForgetBotPlanHistory(uint32_t guid, const char* reason) {
	const bool justUsed = s_zLastPortalUsed.erase(guid) > 0;
	const size_t neg = std::erase_if(s_zNegCache, [guid](const auto& kv) { return kv.second.guid == guid; });
	const size_t backoff = std::erase_if(s_zAbortBackoff, [guid](const auto& kv) { return kv.second.guid == guid; });
	std::erase_if(s_zStallMemory, [guid](const auto& kv) { return kv.second.guid == guid; }); // #310: justUsed-keyed
	const bool hop = s_plannedHop.erase(guid) > 0;
	s_zLegPlan.erase(guid);
	s_zPlanWait.erase(guid);
	const bool any = justUsed || neg > 0 || backoff > 0 || hop;
	if (any) {
		botlog::debug("[ZPLAN_FORGET] guid={} reason={} justUsed={} negPerBot={} backoffPerBot={} plannedHop={}", guid,
			reason, justUsed ? 1 : 0, neg, backoff, hop ? 1 : 0);
	}
	return any;
}

// #139 D0: rebuild the precomputed same-floor portal adjacency from the graph and the component
// labels. Runs on every graph load (cache hit or rebuild); it is a pure function of the two, so it is
// not persisted and needs no ZCACHE_VERSION bump. Logged as [ZADJ] with its size and build time.
BotEngine::ZStepPtr BotEngine::zWalkStepsFrom(const Position& origin) {
	if (!zGraphReady_) {
		return nullptr;
	}
	StepReach r(origin, Z_LEG_MAX, Z_END_LEG_BUDGET, &zReachCache_, &zReachHits_, &zReachMisses_, Z_REACH_TTL_MS,
		Z_REACH_CACHE_MAX);
	return r.field();
}

int32_t BotEngine::zInteriorStepsLookup(const Position& a, const Position& b) const {
	auto it = zLandingToPortal_.find(botTileKey(a));
	if (it == zLandingToPortal_.end() || zAdjSteps_.size() != zAdj_.to.size()) {
		return -2;
	}
	const uint32_t i = it->second;
	for (uint32_t e = zAdj_.start[i]; e < zAdj_.start[i + 1]; ++e) {
		const uint32_t t = zAdj_.to[e];
		if (!(t & botnav::ZPortalAdjacency::ADHOC) && zGraph_.at(t).pos == b) {
			return zAdjSteps_[e] == 0xFFFF ? -1 : zAdjSteps_[e];
		}
	}
	return -2;
}

void BotEngine::buildZAdjacency() {
	const int64_t t0 = botMonoMs();
	zAdj_.clear();
	zAdjLandingForced_.clear();
	zAdjPosForced_.clear();
	if (zGraph_.empty()) {
		return;
	}
	const auto& portals = zGraph_.portals();
	// The SAME lookup legCost's interior branch uses: the exact anchor key, no neighbour fallback
	// (the build already projected each anchor's label).
	uint32_t deadEndpoints = 0;
	zAdj_.build(zGraph_, Z_LEG_MAX, [this, &deadEndpoints](const Position& p) -> int64_t {
		auto it = zPortalComponent_.find(botTileKey(p));
		if (it != zPortalComponent_.end()) {
			return static_cast<int64_t>(it->second);
		}
		// D0b: unlabelled. DEAD when nothing in its 3x3 is flood-passable (see ZPortalAdjacency). #139:
		// judged on the bitmap -- the floods' own model -- so the adjacency is a pure function of the
		// zcache and the persisted per-entry walk steps stay aligned with it.
		if (zFloodPassableFast(p.x, p.y, p.z)) {
			return -1;
		}
		for (const auto& d : kNbrOffsets) {
			if (zFloodPassableFast(p.x + d[0], p.y + d[1], p.z)) {
				return -1;
			}
		}
		++deadEndpoints;
		return botnav::ZPortalAdjacency::DEAD;
	});
	zAdjLandingForced_.resize(portals.size());
	zAdjPosForced_.resize(portals.size());
	zLandingToPortal_.clear();
	for (uint32_t i = 0; i < portals.size(); ++i) {
		zAdjLandingForced_[i] = zForcedLandings_.count(botTileKey(portals[i].landing)) ? 1 : 0;
		zAdjPosForced_[i] = zForcedLandings_.count(botTileKey(portals[i].pos)) ? 1 : 0;
		zLandingToPortal_.emplace(botTileKey(portals[i].landing), i);
	}
	// ---- #139 D-real: walk steps per plain entry ----
	{
		uint64_t key = 1469598103934665603ull ^ zAdj_.to.size();
		for (const uint32_t t : zAdj_.to) {
			key = (key ^ t) * 1099511628211ull;
		}
		zAdjStepsKey_ = key;
		zAdjStepsComputed_ = false;
		const int64_t ts = botMonoMs();
		if (!zAdjStepsCached_.empty() && zAdjStepsCachedKey_ == key && zAdjStepsCached_.size() == zAdj_.to.size()) {
			zAdjSteps_ = std::move(zAdjStepsCached_);
		} else {
			zAdjSteps_.assign(zAdj_.to.size(), 0xFFFF);
			botnav::ZStepField f;
			for (uint32_t i = 0; i < portals.size(); ++i) {
				const uint32_t e0 = zAdj_.start[i], e1 = zAdj_.start[i + 1];
				if (e0 == e1) {
					continue;
				}
				const Position& o = portals[i].landing;
				const uint8_t z = o.z;
				auto pass = [z](int32_t x, int32_t y) { return zFloodPassableFast(x, y, z); };
				bool seeded = false;
				if (pass(o.x, o.y)) {
					f.build(pass, o.x, o.y, z, Z_LEG_MAX, o.x, o.y, 0, Z_END_LEG_BUDGET);
					seeded = true;
				} else {
					for (const auto& d : kNbrOffsets) {
						if (pass(o.x + d[0], o.y + d[1])) {
							f.build(pass, o.x, o.y, z, Z_LEG_MAX, o.x + d[0], o.y + d[1], 1, Z_END_LEG_BUDGET);
							seeded = true;
							break;
						}
					}
				}
				for (uint32_t e = e0; e < e1; ++e) {
					if (!seeded || (zAdj_.to[e] & botnav::ZPortalAdjacency::ADHOC)) {
						continue;
					}
					const int32_t st = f.stepsTo(portals[zAdj_.to[e]].pos);
					zAdjSteps_[e] = st >= 0 && st < 0xFFFF ? static_cast<uint16_t>(st) : uint16_t(0xFFFF);
				}
			}
			zAdjStepsComputed_ = true;
		}
		zAdjStepsCached_.clear();
		zAdjStepsCached_.shrink_to_fit();
		uint32_t unreached = 0, longer = 0;
		for (uint32_t i = 0; i < portals.size(); ++i) {
			for (uint32_t e = zAdj_.start[i]; e < zAdj_.start[i + 1]; ++e) {
				if (zAdj_.to[e] & botnav::ZPortalAdjacency::ADHOC) {
					continue;
				}
				if (zAdjSteps_[e] == 0xFFFF) {
					unreached++;
				} else if (zAdjSteps_[e] * 2 > 3 * botnav::zCheb(portals[i].landing, portals[zAdj_.to[e] & ~botnav::ZPortalAdjacency::ADHOC].pos)) {
					longer++;
				}
			}
		}
		botlog::debug("[ZADJ_STEPS] entries={} {} in {} ms: outsideWindow={} stepsOver1.5xCheb={} MB={:.1f}", zAdjSteps_.size(),
			zAdjStepsComputed_ ? "computed" : "from cache", botMonoMs() - ts, unreached, longer,
			zAdjSteps_.size() * 2 / 1048576.0);
	}
	botlog::debug("[ZADJ] portals={} entries={} adhoc={} deadDropped={} deadEndpointProbes={} avgPerPortal={:.0f} MB={:.1f} "
		"built in {} ms",
		portals.size(), zAdj_.to.size(), zAdj_.adhocEntries, zAdj_.deadDropped, deadEndpoints,
		portals.empty() ? 0.0 : static_cast<double>(zAdj_.to.size()) / portals.size(),
		(zAdj_.bytes() + zAdjLandingForced_.size() * 2) / 1048576.0, botMonoMs() - t0);
}

// #138 C': the negative-only connectivity oracle. For every portal, every component in the 3x3 of its
// tile is united with every component in the 3x3 of its landing (see botnav::ZCompOracle for why that
// is a superset of the planner's reach). Rebuilt at every graph load: ~28k portals x 18 lookups.
void BotEngine::buildZOracle() {
	const int64_t t0 = botMonoMs();
	zOracle_ = botnav::ZCompOracle {};
	if (!zLab_.built() || zLab_.components == 0 || !zPass_.built()) {
		botlog::warn("[ZORACLE] not built: no component labels");
		buildZTownReach(); // #389: clears the table and the cached verdicts (it needs the same labels)
		return;
	}
	zOracle_.init(zLab_.components);
	uint32_t portalsUsed = 0;
	std::vector<uint32_t> comps;
	auto collect = [&](const Position& p) {
		for (int k = -1; k < 8; ++k) {
			const int32_t x = p.x + (k < 0 ? 0 : kNbrOffsets[k][0]);
			const int32_t y = p.y + (k < 0 ? 0 : kNbrOffsets[k][1]);
			const int64_t c = zLab_.at(zPass_, x, y, p.z);
			if (c >= 0) {
				comps.push_back(static_cast<uint32_t>(c));
			}
		}
	};
	for (const auto& p : zGraph_.portals()) {
		comps.clear();
		collect(p.pos);
		collect(p.landing);
		for (size_t k = 1; k < comps.size(); ++k) {
			zOracle_.unite(comps[0], comps[k]);
		}
		portalsUsed += comps.empty() ? 0 : 1;
	}
	const uint32_t groups = zOracle_.flatten();
	botlog::debug("[ZORACLE] components={} groups={} portalsUsed={}/{} labelsMB={:.1f} mixedBlocks={} built in {} ms",
		zLab_.components, groups, portalsUsed, zGraph_.size(), zLab_.bytes() / 1048576.0, zLab_.mixedBlocks, botMonoMs() - t0);
	buildZTownReach(); // #389: same labels and portals; the planner verdicts cached for picks are stale now
}

// #389: the town-reach table. The #138 oracle is undirected and unions both 3x3s, so on the mainland it
// joins nearly everything (offline: from Arator's Forbidden Lands tile it "reaches" Darashia, which the
// planner cannot route). This table keeps the portals' direction and attaches a landing only to its own
// component (its 3x3 when it has none), then floods backwards from each temple. Still a superset of the
// planner (no leg-length limit, no level doors), so a 1 bit is not proof. A 0 bit is proof only as far
// as the graph sees every way between floors: scripted step teleports (botnav::kZScriptedSteps) are
// added here, and townPickCore never lets a 0 bit alone move a bot to another town (round 4: Krailos).
// Offline twin: `botnavsim townpick` (tools/botnavsim/navsim.cpp).
void BotEngine::buildZTownReach() {
	const int64_t t0 = botMonoMs();
	zTownReach_.clear();
	zTownReachTowns_ = 0;
	zTownReachUnflooded_ = 0;
	townPickPlans_.clear();
	townPickJobReset("table rebuilt"); // round 5: a queued search holds portal indices of the old graph
	if (!zLab_.built() || zLab_.components == 0 || !zPass_.built()) {
		botlog::warn("[TOWN_PICK] reach table not built: no component labels (picks stay straight-line)");
		return;
	}
	const uint32_t n = zLab_.components;
	auto collect3x3 = [&](const Position& p, std::vector<uint32_t>& out) {
		for (int k = -1; k < 8; ++k) {
			const int32_t x = p.x + (k < 0 ? 0 : kNbrOffsets[k][0]);
			const int32_t y = p.y + (k < 0 ? 0 : kNbrOffsets[k][1]);
			const int64_t c = zLab_.at(zPass_, x, y, p.z);
			if (c >= 0 && static_cast<uint64_t>(c) < n) {
				out.push_back(static_cast<uint32_t>(c));
			}
		}
	};
	// Reverse adjacency, CSR: landing component -> the components a portal is entered from.
	std::vector<std::pair<uint32_t, uint32_t>> edges; // (to, from)
	edges.reserve(zGraph_.size() * 4);
	std::vector<uint32_t> src, dst;
	for (const auto& p : zGraph_.portals()) {
		src.clear();
		dst.clear();
		collect3x3(p.pos, src);
		const int64_t own = zLab_.at(zPass_, p.landing.x, p.landing.y, p.landing.z);
		if (own >= 0 && static_cast<uint64_t>(own) < n) {
			dst.push_back(static_cast<uint32_t>(own));
		} else {
			collect3x3(p.landing, dst);
		}
		for (const uint32_t s : src) {
			for (const uint32_t t : dst) {
				if (s != t) {
					edges.emplace_back(t, s);
				}
			}
		}
	}
	// Round 4: the scripted step teleports the graph cannot see (botnav::kZScriptedSteps; Krailos).
	uint32_t scripted = 0;
	for (const auto& st : botnav::kZScriptedSteps) {
		src.clear();
		dst.clear();
		const Position stepPos(static_cast<uint16_t>(st.x), static_cast<uint16_t>(st.y), static_cast<uint8_t>(st.z));
		const Position landing(static_cast<uint16_t>(st.lx), static_cast<uint16_t>(st.ly), static_cast<uint8_t>(st.lz));
		collect3x3(stepPos, src);
		const int64_t own = zLab_.at(zPass_, landing.x, landing.y, landing.z);
		if (own >= 0 && static_cast<uint64_t>(own) < n) {
			dst.push_back(static_cast<uint32_t>(own));
		} else {
			collect3x3(landing, dst);
		}
		bool added = false;
		for (const uint32_t s : src) {
			for (const uint32_t t : dst) {
				if (s != t) {
					edges.emplace_back(t, s);
					added = true;
				}
			}
		}
		if (added) {
			scripted++;
		} else {
			botlog::warn("[TOWN_PICK] scripted step ({},{},{})->({},{},{}) '{}': no labelled cell beside it or at its landing",
				st.x, st.y, st.z, st.lx, st.ly, st.lz, st.what);
		}
	}
	std::sort(edges.begin(), edges.end());
	edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
	std::vector<uint32_t> head(static_cast<size_t>(n) + 1, 0);
	for (const auto& e : edges) {
		head[e.first + 1]++;
	}
	for (uint32_t i = 0; i < n; ++i) {
		head[i + 1] += head[i];
	}
	zTownReach_.assign(n, 0);
	std::vector<uint32_t> seenAt(n, UINT32_MAX), stack, templeComps;
	for (const auto& [id, town] : g_game().map.towns.getTowns()) {
		if (id == 0 || id >= 64 || !town) {
			continue;
		}
		templeComps.clear();
		collect3x3(town->getTemplePosition(), templeComps);
		// Round 5: and the town's anchor (the street outside a temple a floor off), where picks plan to.
		if (const Position anchor = townPickAnchor(id, town->getTemplePosition()); anchor != town->getTemplePosition()) {
			collect3x3(anchor, templeComps);
		}
		if (templeComps.empty()) {
			zTownReachUnflooded_ |= 1ull << id; // an unlabelled temple: never ruled out (zTownReachMask)
			continue;
		}
		zTownReachTowns_++;
		const uint64_t bit = 1ull << id;
		stack.clear();
		for (const uint32_t c : templeComps) {
			if (seenAt[c] != id) {
				seenAt[c] = id;
				stack.push_back(c);
			}
		}
		while (!stack.empty()) {
			const uint32_t c = stack.back();
			stack.pop_back();
			zTownReach_[c] |= bit;
			for (uint32_t k = head[c]; k < head[c + 1]; ++k) {
				const uint32_t s = edges[k].second;
				if (seenAt[s] != id) {
					seenAt[s] = id;
					stack.push_back(s);
				}
			}
		}
	}
	botlog::debug("[TOWN_PICK] reach table: components={} edges={} scripted={}/{} towns={} KB={} built in {} ms", n, edges.size(),
		scripted, std::size(botnav::kZScriptedSteps), zTownReachTowns_, n * sizeof(uint64_t) / 1024, botMonoMs() - t0);
}

// #389: zOracleVerdict's seed rule (the tile, or its first passable neighbour when it is impassable). The
// bits of a temple with no label (never flooded) are always set: such a temple is never ruled out. O(1).
uint64_t BotEngine::zTownReachMask(const Position& from, int64_t& compOut) const {
	compOut = -1;
	if (zTownReach_.empty()) {
		return ~0ull;
	}
	int64_t seed = zLab_.at(zPass_, from.x, from.y, from.z);
	if (seed < 0 && !zPass_.passable(from.x, from.y, from.z)) {
		for (int k = 0; k < 8; ++k) {
			const int32_t x = from.x + kNbrOffsets[k][0], y = from.y + kNbrOffsets[k][1];
			if (zPass_.passable(x, y, from.z)) {
				seed = zLab_.at(zPass_, x, y, from.z);
				break;
			}
		}
	}
	if (seed < 0 || static_cast<uint64_t>(seed) >= zTownReach_.size()) {
		return ~0ull;
	}
	compOut = seed;
	return zTownReach_[static_cast<size_t>(seed)] | zTownReachUnflooded_;
}

// The planner's own reach rules, read off the labels: the start flood is seeded from `from` or, when
// that is impassable, from its FIRST passable neighbour (LocalReach::ensure); a target is reached
// through itself or any neighbour (LocalReach::reachable). Unreachable only when no component around
// the target shares the start seed's group.
int BotEngine::zOracleVerdict(const Position& from, const Position& target) const {
	if (!zOracle_.built()) {
		return 0;
	}
	int64_t seed = zLab_.at(zPass_, from.x, from.y, from.z);
	if (seed < 0 && !zPass_.passable(from.x, from.y, from.z)) {
		for (int k = 0; k < 8; ++k) {
			const int32_t x = from.x + kNbrOffsets[k][0], y = from.y + kNbrOffsets[k][1];
			if (zPass_.passable(x, y, from.z)) {
				seed = zLab_.at(zPass_, x, y, from.z); // the flood's seed; -1 if that floor is unlabelled
				break;
			}
		}
	}
	if (seed < 0) {
		return 0;
	}
	const uint32_t want = zOracle_.rep(static_cast<uint32_t>(seed));
	bool anyTarget = false;
	for (int k = -1; k < 8; ++k) {
		const int32_t x = target.x + (k < 0 ? 0 : kNbrOffsets[k][0]);
		const int32_t y = target.y + (k < 0 ? 0 : kNbrOffsets[k][1]);
		if (!zPass_.passable(x, y, target.z)) {
			continue;
		}
		const int64_t c = zLab_.at(zPass_, x, y, target.z);
		if (c < 0) {
			return 0; // a passable cell on an unlabelled floor: no verdict
		}
		anyTarget = true;
		if (zOracle_.rep(static_cast<uint32_t>(c)) == want) {
			return 1;
		}
	}
	return anyTarget ? 2 : 0;
}

// #248: zOracleVerdict's reach rules on one floor, without the portal unions: the flood seed is `from`
// or its first passable neighbour, a target is reached through itself or any neighbour. Labels are
// per-floor components, so equal labels = joined on this floor, and a passable cell beside the target in
// another component cannot be joined to `from` by any same-floor walk.
int BotEngine::zSameFloorVerdict(const Position& from, const Position& target) const {
	if (from.z != target.z || !zLab_.built() || !zPass_.built()) {
		return 0;
	}
	int64_t seed = zLab_.at(zPass_, from.x, from.y, from.z);
	if (seed < 0 && !zPass_.passable(from.x, from.y, from.z)) {
		for (int k = 0; k < 8; ++k) {
			const int32_t x = from.x + kNbrOffsets[k][0], y = from.y + kNbrOffsets[k][1];
			if (zPass_.passable(x, y, from.z)) {
				seed = zLab_.at(zPass_, x, y, from.z);
				break;
			}
		}
	}
	if (seed < 0) {
		return 0;
	}
	bool anyTarget = false;
	for (int k = -1; k < 8; ++k) {
		const int32_t x = target.x + (k < 0 ? 0 : kNbrOffsets[k][0]);
		const int32_t y = target.y + (k < 0 ? 0 : kNbrOffsets[k][1]);
		if (!zPass_.passable(x, y, target.z)) {
			continue;
		}
		const int64_t c = zLab_.at(zPass_, x, y, target.z);
		if (c < 0) {
			return 0; // a passable cell on an unlabelled floor: no verdict
		}
		if (c == seed) {
			return 1;
		}
		anyTarget = true;
	}
	return anyTarget ? 2 : 0;
}

// ============================================================================
// #224: tick-sliced admin nav jobs (see ZAdminJob in bot_engine_impl.hpp)
// ============================================================================

std::string BotEngine::zJobStart(std::unique_ptr<ZAdminJob> job) {
	if (zJob_) {
		return fmt::format("[ZJOB] busy: '{}' is running ({}; {} slices so far) -- wait, or `zjob cancel`", zJob_->name,
			zJob_->progress.empty() ? std::string("starting") : zJob_->progress, zJob_->slices);
	}
	if (!zGraphReady_) {
		return "[ZJOB] portal graph not built";
	}
	job->startedMs = botMonoMs();
	const std::string name = job->name;
	zJob_ = std::move(job);
	zAdminResume_.reset();
	zJobGraphTag_ = { zGraph_.portals().data(), zGraph_.size() };
	botlog::debug("[ZJOB] started '{}' (slice {} ms per tick)", name, Z_ADMIN_SLICE_MS);
	return fmt::format("[ZJOB] queued '{}': runs {} ms per bot tick; the result goes to the journal and to `/cavebot zjob`",
		name, Z_ADMIN_SLICE_MS);
}

void BotEngine::zJobTick() {
	ZAdminJob& job = *zJob_;
	auto finish = [&](std::string result) {
		const double wallS = static_cast<double>(botMonoMs() - job.startedMs) / 1000.0;
		result += fmt::format("\n[ZJOB] '{}' done: slices={} workMs={:.0f} maxSliceMs={:.1f} (cpu {:.1f}) wallS={:.1f}", job.name,
			job.slices, static_cast<double>(job.workUs) / 1000.0, job.maxSliceUs / 1000.0, job.maxSliceCpuUs / 1000.0, wallS);
		botlog::debug("{}", result);
		zJobLast_ = std::move(result);
		zJob_.reset();
		zAdminResume_.reset();
	};
	// A graph rebuild (or a cache reload) between two slices invalidates every saved portal index.
	if (!zGraphReady_ || zJobGraphTag_.first != zGraph_.portals().data() || zJobGraphTag_.second != zGraph_.size()) {
		finish(fmt::format("[ZJOB] '{}' cancelled: the portal graph changed under it", job.name));
		return;
	}
	const auto t0 = std::chrono::steady_clock::now();
	const uint64_t cpu0 = botThreadCpuUs();
	const bool done = job.step(botnav::zSteadyMs() + Z_ADMIN_SLICE_MS);
	const uint64_t cpuUs = botThreadCpuUs() - cpu0;
	const auto us = static_cast<uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
	job.slices++;
	job.workUs += us;
	if (us > job.maxSliceUs) {
		job.maxSliceUs = static_cast<uint32_t>(std::min<uint64_t>(us, UINT32_MAX));
		job.maxSliceCpuUs = static_cast<uint32_t>(std::min<uint64_t>(cpuUs, UINT32_MAX));
	}
	if (done) {
		finish(std::move(job.result));
	}
}

std::string BotEngine::zJobCommand(const std::string& arg) {
	if (arg == "cancel") {
		if (!zJob_) {
			return "[ZJOB] nothing running";
		}
		const std::string name = zJob_->name;
		zJob_.reset();
		zAdminResume_.reset();
		botlog::debug("[ZJOB] '{}' cancelled by command", name);
		return fmt::format("[ZJOB] '{}' cancelled", name);
	}
	if (zJob_) {
		return fmt::format("[ZJOB] running '{}' for {:.1f} s: {} | slices={} workMs={:.0f} maxSliceMs={:.1f}", zJob_->name,
			static_cast<double>(botMonoMs() - zJob_->startedMs) / 1000.0,
			zJob_->progress.empty() ? std::string("starting") : zJob_->progress, zJob_->slices,
			static_cast<double>(zJob_->workUs) / 1000.0, zJob_->maxSliceUs / 1000.0);
	}
	return zJobLast_.empty() ? std::string("[ZJOB] idle, no result yet") : "[ZJOB] idle; last result:\n" + zJobLast_;
}

int BotEngine::zAdminPlanSlice(const Position& from, const Position& to, std::vector<botnav::ZRouteHop>& hops, bool useAdj,
                               int64_t deadlineMs, ZPlanCost& acc) {
	// Both kernels resume their search across slices (the first runner restarted the adjacency
	// kernel with a growing budget and then handed failing plans to the slower reference kernel:
	// zoracle 200 took ~30 min and its slices reached 33 ms).
	const bool savedUseAdj = zPlanUseAdj_;
	zPlanUseAdj_ = useAdj;
	zPlanBenchNoNeg_ = true;
	zAdminSliceMode_ = true;
	zAdminAborted_ = false;
	zAdminDeadlineMs_ = deadlineMs;
	s_zLastPlanCost = ZPlanCost {};
	const bool ok = zPlanFullRoute(from, to, hops);
	zAdminSliceMode_ = false;
	zPlanBenchNoNeg_ = false;
	zPlanUseAdj_ = savedUseAdj;
	const ZPlanCost& c = s_zLastPlanCost;
	acc.totalUs += c.totalUs;
	acc.floodUs += c.floodUs;
	acc.floods += c.floods;
	acc.floodCells += c.floodCells;
	acc.settles += c.settles;
	acc.legCalls += c.legCalls;
	acc.legStart += c.legStart;
	acc.legTarget += c.legTarget;
	acc.legComp += c.legComp;
	acc.legAdhoc += c.legAdhoc;
	if (!ok && zAdminAborted_) {
		return -1;
	}
	zAdminResume_.reset();
	acc.hops = static_cast<uint32_t>(hops.size());
	acc.result = ok ? "ok" : "fail";
	return ok ? 1 : 0;
}

// `/cavebot zoracle [N]` (default 200, max 2000): the oracle against the real planner. Pairs are drawn
// two ways -- near random portal landings (|dz| <= 2, Chebyshev <= 120: mostly routable) and random
// passable cells on the same or an adjacent floor (mostly not) -- and each is planned as an admin call
// with the oracle OFF. falseUnreachable (oracle "unreachable", planner found a route) must be 0.
// #224: a tick-sliced job (the admin plans run in slices, see zAdminPlanSlice).
std::string BotEngine::zOracleCheck(uint32_t samples) {
	if (!zGraphReady_ || !zOracle_.built()) {
		return "[ZORACLE_CHECK] graph or oracle not built";
	}
	struct S {
		std::mt19937 rng { 138 };
		std::uniform_int_distribution<uint32_t> pickPortal, pickBlock, pickCell { 0, 255 };
		std::vector<std::array<int32_t, 3>> blockXYZ; // block id -> (sx, sy, z), for the random-cell sampler
		uint32_t samples = 0, s = 0, tested = 0, routed = 0, oracleUnreach = 0, falseUnreach = 0, missed = 0, noVerdict = 0;
		uint64_t oracleNs = 0, failUs = 0, failRuns = 0;
		bool inPlan = false;
		int verdict = 0;
		Position from, to;
		std::vector<botnav::ZRouteHop> hops;
		ZPlanCost cost;
		std::string detail;
	};
	auto st = std::make_shared<S>();
	st->samples = samples;
	st->pickPortal = std::uniform_int_distribution<uint32_t>(0, static_cast<uint32_t>(zGraph_.portals().size() - 1));
	st->pickBlock = std::uniform_int_distribution<uint32_t>(0, zPass_.blockCount() - 1);
	st->blockXYZ.resize(zPass_.blockCount());
	zPass_.forEachBlock([&](int32_t bsx, int32_t bsy, uint8_t bz, uint32_t id) {
		st->blockXYZ[id] = { bsx, bsy, bz };
	});
	auto job = std::make_unique<ZAdminJob>();
	job->name = fmt::format("zoracle {}", samples);
	job->step = [this, st, self = job.get()](int64_t deadlineMs) -> bool {
		S& s = *st;
		const auto& portals = zGraph_.portals();
		auto passableNear = [this](const Position& p, Position& out) {
			for (int k = -1; k < 8; ++k) {
				const int32_t x = p.x + (k < 0 ? 0 : kNbrOffsets[k][0]), y = p.y + (k < 0 ? 0 : kNbrOffsets[k][1]);
				if (zPass_.passable(x, y, p.z)) {
					out = Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y), p.z);
					return true;
				}
			}
			return false;
		};
		auto randomCell = [&](Position& out, int32_t nearZ) {
			for (int t = 0; t < 512; ++t) {
				const uint32_t b = s.pickBlock(s.rng);
				const auto& xyz = s.blockXYZ[b];
				if (nearZ >= 0 && std::abs(xyz[2] - nearZ) > 1) {
					continue;
				}
				const uint32_t c0 = s.pickCell(s.rng);
				for (uint32_t c = 0; c < 256; ++c) {
					const uint32_t cc = (c0 + c) & 255;
					if (zPass_.bitAt(b, cc)) {
						out = Position(static_cast<uint16_t>(xyz[0] * 16 + static_cast<int32_t>(cc & 15)),
						               static_cast<uint16_t>(xyz[1] * 16 + static_cast<int32_t>(cc >> 4)), static_cast<uint8_t>(xyz[2]));
						return true;
					}
				}
			}
			return false;
		};
		while (botnav::zSteadyMs() <= deadlineMs) {
			if (!s.inPlan) {
				if (s.s >= s.samples * 16 || s.tested >= s.samples) {
					break;
				}
				const uint32_t si = s.s++;
				Position from, to;
				if (si % 2 == 0) {
					const Position& li = portals[s.pickPortal(s.rng)].landing;
					if (!passableNear(li, from)) {
						continue;
					}
					bool found = false;
					for (int t = 0; t < 64 && !found; ++t) {
						const Position& lj = portals[s.pickPortal(s.rng)].landing;
						found = std::abs(static_cast<int32_t>(lj.z) - static_cast<int32_t>(li.z)) <= 2 && botnav::zCheb(li, lj) <= 120
							&& !(lj == li) && passableNear(lj, to);
					}
					if (!found) {
						continue;
					}
				} else if (!randomCell(from, -1) || !randomCell(to, from.z)) {
					continue;
				}
				s.tested++;
				s.from = from;
				s.to = to;
				const auto a = std::chrono::steady_clock::now();
				s.verdict = zOracleVerdict(from, to);
				s.oracleNs += static_cast<uint64_t>(
					std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - a).count());
				s.cost = ZPlanCost {};
				s.inPlan = true;
			}
			const bool savedOff = zOracleOff_;
			zOracleOff_ = true;
			const int r = zAdminPlanSlice(s.from, s.to, s.hops, zPlanUseAdj_, deadlineMs, s.cost);
			zOracleOff_ = savedOff;
			if (r < 0) {
				self->progress = fmt::format("{}/{} pairs", s.tested - 1, s.samples);
				return false;
			}
			s.inPlan = false;
			const bool ok = r == 1;
			s.routed += ok ? 1 : 0;
			if (!ok) {
				s.failUs += s.cost.totalUs;
				s.failRuns++;
			}
			s.noVerdict += s.verdict == 0 ? 1 : 0;
			if (s.verdict == 2) {
				s.oracleUnreach++;
				if (ok) {
					s.falseUnreach++;
					if (s.falseUnreach <= 8) {
						s.detail += fmt::format("\n[ZORACLE_CHECK] FALSE-UNREACHABLE ({},{},{})->({},{},{}) hops={}", s.from.x,
							s.from.y, s.from.z, s.to.x, s.to.y, s.to.z, s.hops.size());
					}
				}
			} else if (!ok) {
				s.missed++; // planner failed, the oracle had no proof (leg length, direction, budget...)
			}
		}
		if (s.inPlan || (s.s < s.samples * 16 && s.tested < s.samples)) {
			self->progress = fmt::format("{}/{} pairs", s.tested, s.samples);
			return false;
		}
		self->result = fmt::format("[ZORACLE_CHECK] tested={} routed={} oracleUnreachable={} falseUnreachable={} "
			"failedWithoutProof={} noVerdict={} oracleNsAvg={:.0f} plannerFailUsAvg={:.0f} : {}{}",
			s.tested, s.routed, s.oracleUnreach, s.falseUnreach, s.missed, s.noVerdict,
			s.tested ? static_cast<double>(s.oracleNs) / s.tested : 0.0,
			s.failRuns ? static_cast<double>(s.failUs) / static_cast<double>(s.failRuns) : 0.0,
			s.falseUnreach == 0 ? "PASS" : "FAIL", s.detail);
		return true;
	};
	return zJobStart(std::move(job));
}

// #137 B: `/cavebot zpass parity [z]`. Every present cell of the sweep box: the live predicate vs the
// bitmap. Right after a rebuild the answer must be 0 mismatches (both come from the same function on
// the same tiles). After a cache load days later, the expected residue is player-moved items, mostly
// inside houses -- reported by category so a real predicate drift (the 063a6c301 windows class)
// stands out from it. Also times both predicates per cell. #224: a tick-sliced job, one (sector,
// floor) of 256 cells per unit.
std::string BotEngine::zPassParity(int32_t onlyZ) {
	if (!zPass_.built()) {
		return "[ZPASS_PARITY] bitmap not built";
	}
	struct S {
		int32_t onlyZ = -1;
		uint32_t sectorIdx = 0; // (sx, sy) in sweep order
		int32_t z = 0;
		uint64_t cells = 0, livePass = 0, bitPass = 0, liveOnly = 0, bitOnly = 0, inHouse = 0, materialized = 0;
		uint64_t liveNs = 0, bitNs = 0;
		std::string samples;
		int shown = 0, shownBit = 0;
	};
	auto st = std::make_shared<S>();
	st->onlyZ = onlyZ;
	auto job = std::make_unique<ZAdminJob>();
	job->name = fmt::format("zpass parity {}", onlyZ < 0 ? std::string("all") : std::to_string(onlyZ));
	job->step = [this, st, self = job.get()](int64_t deadlineMs) -> bool {
		S& s = *st;
		constexpr int32_t SWEEP_MIN = 24576, SWEEP_MAX = 40960; // buildZPortalGraph's sweep box
		constexpr uint32_t PER_AXIS = static_cast<uint32_t>((SWEEP_MAX - SWEEP_MIN) / SECTOR_SIZE);
		uint32_t probes = 0;
		while (s.sectorIdx < PER_AXIS * PER_AXIS) {
			if ((++probes & 1023u) == 0 && botnav::zSteadyMs() > deadlineMs) {
				self->progress = fmt::format("sector {}/{} cells={} mismatches={}", s.sectorIdx, PER_AXIS * PER_AXIS, s.cells,
					s.liveOnly + s.bitOnly);
				return false;
			}
			const int32_t sx = SWEEP_MIN + static_cast<int32_t>(s.sectorIdx / PER_AXIS) * SECTOR_SIZE;
			const int32_t sy = SWEEP_MIN + static_cast<int32_t>(s.sectorIdx % PER_AXIS) * SECTOR_SIZE;
			MapSector* sector = g_game().map.getMapSector(static_cast<uint32_t>(sx), static_cast<uint32_t>(sy));
			if (!sector || s.z >= static_cast<int32_t>(MAP_MAX_LAYERS)) {
				s.sectorIdx++;
				s.z = 0;
				continue;
			}
			const int32_t z = s.z;
			if ((s.onlyZ >= 0 && z != s.onlyZ) || !sector->getFloor(static_cast<uint8_t>(z))) {
				s.z++;
				continue;
			}
			if (botnav::zSteadyMs() > deadlineMs) {
				self->progress = fmt::format("sector {}/{} cells={} mismatches={}", s.sectorIdx, PER_AXIS * PER_AXIS, s.cells,
					s.liveOnly + s.bitOnly);
				return false; // this floor not started: done next slice
			}
			s.z++;
			for (int32_t i = 0; i < SECTOR_SIZE; ++i) {
				for (int32_t j = 0; j < SECTOR_SIZE; ++j) {
					const int32_t x = sx + i, y = sy + j;
					const auto a = std::chrono::steady_clock::now();
					const bool live = zFloodPassableAt(x, y, z);
					const auto b = std::chrono::steady_clock::now();
					const bool bit = zPass_.passable(x, y, z);
					const auto c = std::chrono::steady_clock::now();
					s.liveNs += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
					s.bitNs += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(c - b).count());
					++s.cells;
					s.livePass += live ? 1 : 0;
					s.bitPass += bit ? 1 : 0;
					if (live == bit) {
						continue;
					}
					(live ? s.liveOnly : s.bitOnly)++;
					const ZCell zc = zCellAt(x, y, z);
					const uint32_t houseId = zc.tile ? (zc.tile->getHouse() ? zc.tile->getHouse()->getId() : 0)
					                                 : (zc.cached ? zc.cached->houseId : 0);
					s.inHouse += houseId != 0 ? 1 : 0;
					s.materialized += zc.tile ? 1 : 0;
					// #225: 10 samples per direction, with the cell's item ids, so a predicate drift (one
					// kind of item, both directions) reads differently from world changes since the build.
					int& shownDir = live ? s.shown : s.shownBit;
					if (shownDir++ < 10) {
						std::string ids;
						if (zc.tile) {
							if (const auto* items = zc.tile->getItemList()) {
								for (const auto& it : *items) {
									ids += fmt::format(" {}", it->getID());
								}
							}
						} else if (zc.cached) {
							for (const auto& it : zc.cached->items) {
								ids += fmt::format(" {}", it->id);
							}
						}
						s.samples += fmt::format("  ({},{},{}) live={} bitmap={} house={} materialized={} items:{}\n", x, y, z, live ? 1 : 0,
							bit ? 1 : 0, houseId, zc.tile ? 1 : 0, ids.empty() ? std::string(" -") : ids);
					}
				}
			}
		}
		self->result = fmt::format("[ZPASS_PARITY] floors={} cells={} livePassable={} bitmapPassable={} mismatches={} (liveOnly={} "
			"bitmapOnly={} inHouse={} materialized={}) liveNsPerCell={:.0f} bitmapNsPerCell={:.1f}\n{}",
			s.onlyZ < 0 ? std::string("all") : std::to_string(s.onlyZ), s.cells, s.livePass, s.bitPass, s.liveOnly + s.bitOnly,
			s.liveOnly, s.bitOnly, s.inHouse, s.materialized,
			s.cells ? static_cast<double>(s.liveNs) / static_cast<double>(s.cells) : 0.0,
			s.cells ? static_cast<double>(s.bitNs) / static_cast<double>(s.cells) : 0.0, s.samples);
		return true;
	};
	return zJobStart(std::move(job));
}

// #139 D0: live parity behind `/cavebot zparity [N]` (#224: default 3, max 20, a tick-sliced job).
// Samples N (start, target) pairs next to random portal landings (|dz| <= 2, Chebyshev <= 120, so
// most pairs need the graph), plans each with the reference kernel (twice: the first run warms the
// reach cache, the second is timed) and with the adjacency kernel, as admin calls (no negative cache,
// no blacklist), and counts verdict/route mismatches. The reference search resumes across slices, so
// its ~1 s per plan no longer freezes the server; usRef/usAdj are summed over each plan's slices.
std::string BotEngine::zParity(uint32_t samples) {
	if (!zGraphReady_ || !zAdj_.built()) {
		return "zparity: graph or adjacency not built";
	}
	struct S {
		std::mt19937 rng { 213 };
		std::uniform_int_distribution<uint32_t> pick;
		uint32_t samples = 0, s = 0, tested = 0, routed = 0, mismatches = 0;
		uint64_t usRef = 0, usAdj = 0, legsRef = 0, legsAdj = 0;
		int phase = 0; // 0 sample, 1 ref (warm), 2 ref (timed), 3 adj
		Position from, to;
		std::vector<botnav::ZRouteHop> hRef, hRef2, hAdj;
		bool okRef = false;
		ZPlanCost c1, c2, c3;
		std::string detail;
	};
	auto st = std::make_shared<S>();
	st->samples = samples;
	st->pick = std::uniform_int_distribution<uint32_t>(0, static_cast<uint32_t>(zGraph_.portals().size() - 1));
	auto job = std::make_unique<ZAdminJob>();
	job->name = fmt::format("zparity {}", samples);
	job->step = [this, st, self = job.get()](int64_t deadlineMs) -> bool {
		S& s = *st;
		const auto& portals = zGraph_.portals();
		auto passableNear = [](const Position& p, Position& out) {
			if (zFloodPassableAt(p.x, p.y, p.z)) {
				out = p;
				return true;
			}
			for (const auto& d : kNbrOffsets) {
				if (zFloodPassableAt(p.x + d[0], p.y + d[1], p.z)) {
					out = Position(static_cast<uint16_t>(p.x + d[0]), static_cast<uint16_t>(p.y + d[1]), p.z);
					return true;
				}
			}
			return false;
		};
		while (botnav::zSteadyMs() <= deadlineMs) {
			if (s.phase == 0) {
				if (s.s >= s.samples * 8 || s.tested >= s.samples) {
					break;
				}
				s.s++;
				const Position& li = portals[s.pick(s.rng)].landing;
				Position from, to;
				if (!passableNear(li, from)) {
					continue;
				}
				bool found = false;
				for (int t = 0; t < 64 && !found; ++t) {
					const Position& lj = portals[s.pick(s.rng)].landing;
					if (std::abs(static_cast<int32_t>(lj.z) - static_cast<int32_t>(li.z)) <= 2 && botnav::zCheb(li, lj) <= 120
					    && !(lj == li) && passableNear(lj, to)) {
						found = true;
					}
				}
				if (!found) {
					continue;
				}
				s.tested++;
				s.from = from;
				s.to = to;
				s.c1 = s.c2 = s.c3 = ZPlanCost {};
				s.phase = 1;
			}
			std::vector<botnav::ZRouteHop>& hops = s.phase == 1 ? s.hRef : (s.phase == 2 ? s.hRef2 : s.hAdj);
			ZPlanCost& acc = s.phase == 1 ? s.c1 : (s.phase == 2 ? s.c2 : s.c3);
			const int r = zAdminPlanSlice(s.from, s.to, hops, s.phase == 3, deadlineMs, acc);
			if (r < 0) {
				self->progress = fmt::format("pair {}/{} {}", s.tested, s.samples, s.phase == 3 ? "adj" : "ref");
				return false;
			}
			if (s.phase == 1) {
				s.okRef = r == 1;
				s.phase = 2;
				continue;
			}
			if (s.phase == 2) {
				s.usRef += s.c2.totalUs;
				s.legsRef += s.c2.legCalls;
				s.phase = 3;
				continue;
			}
			const bool okAdj = r == 1;
			s.usAdj += s.c3.totalUs;
			s.legsAdj += s.c3.legCalls;
			bool same = s.okRef == okAdj && s.hRef.size() == s.hAdj.size();
			for (size_t k = 0; same && k < s.hRef.size(); ++k) {
				same = s.hRef[k].portalIdx == s.hAdj[k].portalIdx;
			}
			s.routed += s.okRef ? 1 : 0;
			if (!same) {
				s.mismatches++;
				if (s.mismatches <= 8) {
					s.detail += fmt::format("\n[ZPARITY] MISMATCH ({},{},{})->({},{},{}) ref={}/{} adj={}/{}", s.from.x, s.from.y,
						s.from.z, s.to.x, s.to.y, s.to.z, s.okRef ? "ok" : "no", s.hRef.size(), okAdj ? "ok" : "no", s.hAdj.size());
				}
			}
			s.phase = 0;
		}
		if (s.phase != 0 || (s.s < s.samples * 8 && s.tested < s.samples)) {
			self->progress = fmt::format("pair {}/{}", s.tested, s.samples);
			return false;
		}
		const double t = s.tested ? static_cast<double>(s.tested) : 1.0;
		self->result = fmt::format(
			"[ZPARITY] tested={} routed={} mismatches={} usRef={:.0f} usAdj={:.0f} speedup={:.1f}x legsRef={:.0f} legsAdj={:.0f} : {}{}",
			s.tested, s.routed, s.mismatches, static_cast<double>(s.usRef) / t, static_cast<double>(s.usAdj) / t,
			s.usAdj ? static_cast<double>(s.usRef) / static_cast<double>(s.usAdj) : 0.0, static_cast<double>(s.legsRef) / t,
			static_cast<double>(s.legsAdj) / t, s.mismatches == 0 ? "PASS" : "FAIL", s.detail);
		return true;
	};
	return zJobStart(std::move(job));
}

// `/cavebot zbench x1,y1,z1 x2,y2,z2 [N] [cold]`: replay one pair as an admin plan N times (default 3,
// max 20) and report each run's cost split, summed over its slices. `cold` drops the shared reach
// cache before the first run, so run 1 = a cold plan and runs 2..N = warm. #224: a tick-sliced job
// (under `zkernel ref` one run is ~1 s of work).
std::string BotEngine::zBenchStart(const Position& from, const Position& to, int runs, bool cold) {
	if (!zGraphReady_) {
		return "zbench: portal graph not built";
	}
	struct S {
		Position from, to;
		int runs = 3, i = 0;
		bool cold = false, started = false;
		std::vector<botnav::ZRouteHop> hops;
		ZPlanCost c;
		std::string out;
	};
	auto st = std::make_shared<S>();
	st->from = from;
	st->to = to;
	st->runs = runs;
	st->cold = cold;
	st->out = fmt::format("[ZBENCH] ({},{},{})->({},{},{}) runs={} kernel={}{}\n", from.x, from.y, from.z, to.x, to.y, to.z, runs,
		zPlanUseAdj_ ? "adj" : "ref", cold ? " (cold start)" : "");
	auto job = std::make_unique<ZAdminJob>();
	job->name = fmt::format("zbench ({},{},{})->({},{},{}) x{}", from.x, from.y, from.z, to.x, to.y, to.z, runs);
	job->step = [this, st, self = job.get()](int64_t deadlineMs) -> bool {
		S& s = *st;
		if (!s.started) {
			s.started = true;
			if (s.cold) {
				zReachCache_.clear();
			}
		}
		while (s.i < s.runs && botnav::zSteadyMs() <= deadlineMs) {
			const int r = zAdminPlanSlice(s.from, s.to, s.hops, zPlanUseAdj_, deadlineMs, s.c);
			if (r < 0) {
				break;
			}
			const ZPlanCost& c = s.c;
			s.out += fmt::format("[ZBENCH] run={} result={} hops={} totalUs={} floodUs={} searchUs={} floods={} floodCells={} "
				"settles={} legs={} (start={} target={} comp={} adhoc={})",
				s.i + 1, c.result, c.hops, c.totalUs, c.floodUs, c.totalUs > c.floodUs ? c.totalUs - c.floodUs : 0, c.floods,
				c.floodCells, c.settles, c.legCalls, c.legStart, c.legTarget, c.legComp, c.legAdhoc);
			if (s.i == 0 && !s.hops.empty()) {
				s.out += " route:";
				for (const auto& h : s.hops) {
					s.out += fmt::format(" {}@({},{},{})", botnav::zPortalKindName(h.portal.kind), h.portal.pos.x, h.portal.pos.y,
						h.portal.pos.z);
				}
			}
			s.out += "\n";
			s.c = ZPlanCost {};
			s.i++;
		}
		if (s.i < s.runs) {
			self->progress = fmt::format("run {}/{}", s.i + 1, s.runs);
			return false;
		}
		self->result = std::move(s.out);
		return true;
	};
	return zJobStart(std::move(job));
}

// ============================================================================
// #140: whole-map sparse navdump (v3) for offline POI-route generation/validation
// ============================================================================

// The dump flags of one cell, WITHOUT materialising it (live tile when one exists, else the BasicTile
// cache, exactly like the zgraph sweep). NAV_WALKABLE is the bot A*'s static answer: what
// getPathfindingTile's queryAdd (FLAG_PATHFINDING | FLAG_IGNOREFIELDDAMAGE | FLAG_IGNOREBLOCKITEM)
// returns for a bot with no creature on the tile -- ground present, not a floor change or teleport,
// no IMMOVABLE blockSolid item (moveable ones are pushed; blockPathFind is ignored), not one of the
// two scripted bot-avoid teleporters. The region dumps used canWalkTo on materialised tiles, which
// also counted the creature standing there; the world dump deliberately does not.
static uint8_t zNavDumpFlags(const ZCell& c, int32_t x, int32_t y, int32_t z) {
	if (!c.exists()) {
		return 0;
	}
	bool hasGround = false, fc = false, tp = false, pz = false, house = false, door = false, levelDoor = false,
	     solidImmovable = false;
	auto item = [&](uint16_t id, uint16_t aid, uint16_t uid) {
		const ItemType& t = Item::items[id];
		if (t.blockSolid && (!t.movable || uid != 0)) {
			solidImmovable = true;
		}
		// #341: every door a bot's door action opens, key-locked ones included (key_door.lua's bypass),
		// exactly like the flood bitmap. A level door is also flagged NAV_LEVEL_DOOR so botnavsim
		// --level can apply the gate the live door BFS applies (the aid is in the trigger section).
		// #346: an aid-0 quest door with no uid is sealed for everybody, so it is a wall here as in the
		// bitmap (an aid-0 LEVEL door stays NAV_LEVEL_DOOR: botnavsim walls it from the trigger aid).
		if (!door && BotEngine::getDoorTable().count(id)) {
			const BotDoorKind kind = BotEngine::doorKind(id);
			ZDoorGate g;
			zDoorGateOf(g, kind, aid, uid, c);
			if (kind == BotDoorKind::QUEST && zDoorSealed(g)) {
				return;
			}
			door = true;
			levelDoor = g.kind == BotDoorKind::LEVEL; // g.kind: a quest aid on a level item is QUEST
		}
	};
	if (c.tile) {
		const auto& g = c.tile->getGround();
		hasGround = g != nullptr;
		fc = c.tile->hasFlag(TILESTATE_FLOORCHANGE);
		tp = c.tile->hasFlag(TILESTATE_TELEPORT);
		pz = c.tile->hasFlag(TILESTATE_PROTECTIONZONE);
		house = c.tile->getHouse() != nullptr;
		if (g) {
			item(g->getID(), g->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID), g->getAttribute<uint16_t>(ItemAttribute_t::UNIQUEID));
		}
		if (const auto* items = c.tile->getItemList()) {
			for (const auto& it : *items) {
				item(it->getID(), it->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID), it->getAttribute<uint16_t>(ItemAttribute_t::UNIQUEID));
			}
		}
	} else {
		const BasicTile* bt = c.cached;
		hasGround = bt->ground != nullptr;
		fc = cachedFcFlags(bt) != 0;
		pz = (bt->flags & TILESTATE_PROTECTIONZONE) != 0;
		house = bt->houseId != 0;
		if (bt->ground) {
			item(bt->ground->id, bt->ground->actionId, bt->ground->uniqueId);
		}
		for (const auto& it : bt->items) {
			item(it->id, it->actionId, it->uniqueId);
			if (Item::items[it->id].isTeleport() || it->destX != 0 || it->destY != 0) {
				tp = true; // the type, like Item::getTeleport() (see zFloodPassableCell)
			}
		}
	}
	const bool botAvoidTeleporter = (x == 32131 && y == 31361 && z == 12) || (x == 33158 && y == 32634 && z == 8); // tile.cpp
	uint8_t f = 0;
	if (hasGround) {
		f |= botnav::NAV_HAS_GROUND;
	}
	if (fc) {
		f |= botnav::NAV_FLOORCHANGE;
	}
	if (tp) {
		f |= botnav::NAV_TELEPORT;
	}
	if (pz) {
		f |= botnav::NAV_PROTECTIONZONE;
	}
	if (door) {
		f |= botnav::NAV_DOOR;
	}
	if (levelDoor) {
		f |= botnav::NAV_LEVEL_DOOR;
	}
	if (house) {
		f |= botnav::NAV_HOUSE;
	}
	if (hasGround && !fc && !tp && !solidImmovable && !botAvoidTeleporter) {
		f |= botnav::NAV_WALKABLE;
	}
	return f;
}

// #227: the scripted-interaction half of a cell (see botnav::NavTriggerFlag), from the same live tile or
// BasicTile cache as zNavDumpFlags. Position-registered MoveEvents are added once, from the registry, at
// the tail. Action ids / unique ids are what the Lua map loaders (lever, door_quest, teleport_item ...)
// stamp on the items a script answers to; the Actions registry itself is private to stock canary, so a
// carried id is the evidence, and a MoveEvent keyed on it upgrades the cell to a step-in trigger.
static uint8_t zNavDumpTrigger(const ZCell& c, uint16_t& aidOut) {
	aidOut = 0;
	if (!c.exists()) {
		return 0;
	}
	uint8_t f = 0;
	auto item = [&](uint16_t aid, uint16_t uid) {
		if (aid != 0) {
			f |= botnav::NAV_TRIG_USE;
			if (aidOut == 0) {
				aidOut = aid;
			}
			if (g_moveEvents().hasActionId(aid)) {
				f |= botnav::NAV_TRIG_STEP;
			}
		}
		if (uid != 0) {
			f |= botnav::NAV_TRIG_USE;
			if (g_moveEvents().hasUniqueId(uid)) {
				f |= botnav::NAV_TRIG_STEP;
			}
		}
	};
	if (c.tile) {
		auto live = [&](const std::shared_ptr<Item>& it) {
			item(it->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID), it->getAttribute<uint16_t>(ItemAttribute_t::UNIQUEID));
		};
		if (const auto& g = c.tile->getGround()) {
			live(g);
		}
		if (const auto* items = c.tile->getItemList()) {
			for (const auto& it : *items) {
				live(it);
			}
		}
	} else {
		const BasicTile* bt = c.cached;
		if (bt->ground) {
			item(bt->ground->actionId, bt->ground->uniqueId);
		}
		for (const auto& it : bt->items) {
			item(it->actionId, it->uniqueId);
		}
	}
	return f;
}

// What the residents' rules ask about one tile. The dump's two answers, plus what the offline check cannot
// see: an item that blocks although it could be moved, a field, and a step script on a position or an item id.
botresident::TileFacts BotEngine::residentTileFacts(const botresident::Cell& c) const {
	const ZCell cell = zCellAt(c.x, c.y, c.z);
	if (!cell.exists()) {
		return {};
	}
	uint16_t aid = 0;
	botresident::TileFacts facts = botresident::factsOf(zNavDumpFlags(cell, c.x, c.y, c.z), zNavDumpTrigger(cell, aid));
	static const std::unordered_set<int32_t> s_stepItems = [] {
		std::unordered_set<int32_t> out;
		for (const auto& [id, events] : g_moveEvents().getItemIdMap()) {
			if (!events.moveEvent[MOVE_EVENT_STEP_IN].empty() || !events.moveEvent[MOVE_EVENT_STEP_OUT].empty()) {
				out.insert(id);
			}
		}
		return out;
	}();
	const auto look = [&](uint16_t id) {
		const ItemType& type = Item::items[id];
		if (type.blockSolid || type.isMagicField()) {
			facts.walkable = false;
		}
		if (s_stepItems.contains(id)) {
			facts.scripted = true;
		}
	};
	if (cell.tile) {
		if (const auto& ground = cell.tile->getGround()) {
			look(ground->getID());
		}
		if (const auto* items = cell.tile->getItemList()) {
			for (const auto& item : *items) {
				look(item->getID());
			}
		}
	} else {
		if (cell.cached->ground) {
			look(cell.cached->ground->id);
		}
		for (const auto& item : cell.cached->items) {
			look(item->id);
		}
	}
	if (g_moveEvents().hasPosition(Position(static_cast<uint16_t>(c.x), static_cast<uint16_t>(c.y), static_cast<uint8_t>(c.z)))) {
		facts.scripted = true;
	}
	return facts;
}

// `/cavebot dumpnav world [file]`: the whole sweep box as a v3 sparse dump (default
// navdump_world.bin in the server's working directory). A tick-sliced job: one (sector, floor) of
// 256 cells per unit, streamed to disk as it goes; the portal section is the live graph itself, and
// the anchors are every temple and every city POI.
std::string BotEngine::navDumpWorldStart(const std::string& path) {
	if (!zGraphReady_) {
		return "dumpnav world: portal graph not built";
	}
	struct S {
		std::string path;
		botnav::NavDumpSparseWriter w;
		uint32_t sectorIdx = 0;
		int32_t z = 0;
		uint64_t cells = 0, walkable = 0, fc = 0, house = 0;
		bool scanned = false;
		std::vector<botnav::NavTrigger> triggers; // #227
	};
	// Refuse while another job runs BEFORE opening: begin() truncates, and a repeated command (the
	// manager re-ran one row 9 times at startup, #227) used to zero the head of the dump the running
	// job was still writing -- the job then reported OK over a file no reader could parse.
	if (zJob_) {
		return fmt::format("[ZJOB] busy: '{}' is running ({}) -- wait, or `zjob cancel`", zJob_->name,
			zJob_->progress.empty() ? std::string("starting") : zJob_->progress);
	}
	auto st = std::make_shared<S>();
	st->path = path;
	if (!st->w.begin(path)) {
		return fmt::format("dumpnav world: cannot open {}", path);
	}
	auto job = std::make_unique<ZAdminJob>();
	job->name = fmt::format("dumpnav world {}", path);
	job->step = [this, st, self = job.get()](int64_t deadlineMs) -> bool {
		S& s = *st;
		constexpr int32_t SWEEP_MIN = 24576, SWEEP_MAX = 40960; // buildZPortalGraph's sweep box
		constexpr uint32_t PER_AXIS = static_cast<uint32_t>((SWEEP_MAX - SWEEP_MIN) / SECTOR_SIZE);
		static_assert(SECTOR_SIZE == botnav::NAVDUMP_BLOCK, "the v3 block is one map sector");
		uint32_t probes = 0;
		uint8_t cells[256];
		while (s.sectorIdx < PER_AXIS * PER_AXIS) {
			if ((++probes & 1023u) == 0 && botnav::zSteadyMs() > deadlineMs) {
				self->progress = fmt::format("sector {}/{} blocks={}", s.sectorIdx, PER_AXIS * PER_AXIS, s.w.blocks);
				return false;
			}
			const int32_t sx = SWEEP_MIN + static_cast<int32_t>(s.sectorIdx / PER_AXIS) * SECTOR_SIZE;
			const int32_t sy = SWEEP_MIN + static_cast<int32_t>(s.sectorIdx % PER_AXIS) * SECTOR_SIZE;
			MapSector* sector = g_game().map.getMapSector(static_cast<uint32_t>(sx), static_cast<uint32_t>(sy));
			if (!sector || s.z >= static_cast<int32_t>(MAP_MAX_LAYERS)) {
				s.sectorIdx++;
				s.z = 0;
				continue;
			}
			const int32_t z = s.z;
			if (!sector->getFloor(static_cast<uint8_t>(z))) {
				s.z++;
				continue;
			}
			if (botnav::zSteadyMs() > deadlineMs) {
				self->progress = fmt::format("sector {}/{} blocks={}", s.sectorIdx, PER_AXIS * PER_AXIS, s.w.blocks);
				return false;
			}
			s.z++;
			bool any = false;
			for (int32_t j = 0; j < SECTOR_SIZE; ++j) {
				for (int32_t i = 0; i < SECTOR_SIZE; ++i) {
					const int32_t x = sx + i, y = sy + j;
					const ZCell cell = zCellAt(x, y, z);
					const uint8_t f = zNavDumpFlags(cell, x, y, z);
					cells[(j << 4) | i] = f;
					if (f != 0) {
						uint16_t aid = 0;
						if (const uint8_t tf = zNavDumpTrigger(cell, aid)) {
							s.triggers.push_back({ x, y, z, tf, aid });
						}
					}
					if (f != 0) {
						any = true;
						s.cells++;
						s.walkable += (f & botnav::NAV_WALKABLE) ? 1 : 0;
						s.fc += (f & (botnav::NAV_FLOORCHANGE | botnav::NAV_TELEPORT)) ? 1 : 0;
						s.house += (f & botnav::NAV_HOUSE) ? 1 : 0;
					}
				}
			}
			if (any) {
				s.w.addBlock(sx / SECTOR_SIZE, sy / SECTOR_SIZE, z, cells);
			}
		}
		if (!s.scanned) {
			s.scanned = true; // the tail and the file close get a slice of their own
			self->progress = "writing the tail";
			return false;
		}
		// Tail: the live graph's portals (exactly what the planner uses), temples, city POIs, NPCs.
		botnav::NavDump meta;
		for (const auto& p : zGraph_.portals()) {
			botnav::NavPortal np;
			np.x = p.pos.x;
			np.y = p.pos.y;
			np.z = p.pos.z;
			np.lx = p.landing.x;
			np.ly = p.landing.y;
			np.lz = p.landing.z;
			np.kind = static_cast<uint8_t>(p.kind);
			np.goesDown = p.goesDown ? 1 : 0;
			meta.portals.push_back(np);
		}
		for (const auto& [townId, town] : g_game().map.towns.getTowns()) {
			const auto tp = town->getTemplePosition();
			meta.anchors.push_back({ tp.x, tp.y, tp.z, fmt::format("{}:temple:{}", town->getName(), townId) });
		}
		for (const auto& [townId, pois] : cityPOIs_) {
			for (const auto& poi : pois) {
				meta.anchors.push_back({ poi.pos.x, poi.pos.y, poi.pos.z, fmt::format("town{}:poi:{}", townId, poi.name) });
			}
		}
		for (const auto& npc : botcompat::npcList()) {
			if (npc) {
				const Position np = npc->getPosition();
				meta.npcs.push_back({ np.x, np.y, np.z, npc->getName() });
			}
		}
		// #227 triggers: the swept cells' carried ids, plus every position-registered MoveEvent
		// (the elemental-shrine entrances register positions, not ids), merged onto one record.
		{
			std::map<std::tuple<int32_t, int32_t, int32_t>, size_t> at;
			for (size_t k = 0; k < s.triggers.size(); ++k) {
				at[{ s.triggers[k].x, s.triggers[k].y, s.triggers[k].z }] = k;
			}
			for (const auto& [pos, list] : g_moveEvents().getPositionsMap()) {
				(void)list;
				const auto key = std::make_tuple(static_cast<int32_t>(pos.x), static_cast<int32_t>(pos.y), static_cast<int32_t>(pos.z));
				if (auto it = at.find(key); it != at.end()) {
					s.triggers[it->second].flags |= botnav::NAV_TRIG_STEP;
				} else {
					at[key] = s.triggers.size();
					s.triggers.push_back({ pos.x, pos.y, pos.z, botnav::NAV_TRIG_STEP, 0 });
				}
			}
			meta.triggers = std::move(s.triggers);
		}
		const bool ok = s.w.finish(meta);
		std::error_code ec;
		const auto bytes = std::filesystem::file_size(s.path, ec);
		self->result = fmt::format("[DUMPNAV] v3 world {} -> {} : blocks={} cells={} walkable={} fc={} house={} portals={} anchors={} "
			"npcs={} triggers={} bounds=({},{},{})-({},{},{}) {:.1f} MB",
			ok ? "OK" : "WRITE FAILED", s.path, s.w.blocks, s.cells, s.walkable, s.fc, s.house, meta.portals.size(),
			meta.anchors.size(), meta.npcs.size(), meta.triggers.size(), s.w.minX, s.w.minY, s.w.minZ, s.w.maxX, s.w.maxY, s.w.maxZ,
			ec ? 0.0 : static_cast<double>(bytes) / 1048576.0);
		return true;
	};
	return zJobStart(std::move(job));
}

bool BotEngine::zPlanNextHop(BotState& bot, const Position& target, ZPlannedHop& out, bool forceGraph, size_t* routeHops) {
	std::vector<botnav::ZRouteHop> hops;
	if (!zPlanFullRoute(bot.currentPos, target, hops, forceGraph, bot.guid) || hops.empty()) {
		// The only caller (startFloorChange) falls back to the greedy transition scan either way,
		// which charges no strike; just keep the [ZROUTE] failure count honest (#116 review).
		if (!lastZPlanWasWait()) {
			s_zPlanFail++;
		}
		return false;
	}
	s_zPlanOk++;
	out.portal = hops.front().portal;
	out.plannedAt = OTSYS_TIME();
	if (routeHops) {
		*routeHops = hops.size();
	}
	castLog(bot, fmt::format("ZROUTE: {} hop(s) to ({},{},{}) — next: {} {} at ({},{},{}) lands ({},{},{})",
		hops.size(), target.x, target.y, target.z,
		botnav::zPortalKindName(out.portal.kind), out.portal.goesDown ? "DOWN" : "UP",
		out.portal.pos.x, out.portal.pos.y, out.portal.pos.z,
		out.portal.landing.x, out.portal.landing.y, out.portal.landing.z));
	return true;
}

// ============================================================================
// dumpnav v2 portal collector (exact — same classifier as the graph build)
// ============================================================================

void BotEngine::collectNavPortalsInRegion(int32_t x1, int32_t y1, int32_t z1, int32_t x2, int32_t y2, int32_t z2, std::vector<botnav::NavPortal>& out) {
	std::vector<botnav::ZPortal> cellPortals;
	for (int32_t z = z1; z <= z2; ++z) {
		for (int32_t y = y1; y <= y2; ++y) {
			for (int32_t x = x1; x <= x2; ++x) {
				ZCell c = zCellAt(x, y, z);
				if (!c.exists()) {
					continue;
				}
				cellPortals.clear();
				zClassifyCell(x, y, z, c, cellPortals);
				for (const auto& p : cellPortals) {
					botnav::NavPortal np;
					np.x = p.pos.x;
					np.y = p.pos.y;
					np.z = p.pos.z;
					np.lx = p.landing.x;
					np.ly = p.landing.y;
					np.lz = p.landing.z;
					np.kind = static_cast<uint8_t>(p.kind);
					np.goesDown = p.goesDown ? 1 : 0;
					out.push_back(np);
				}
			}
		}
	}
}

// ============================================================================
// BOT_AMBIENT_ROAM — the reachable-region oracle
//
// Lives in this TU because LocalReach is a file-scope class here and hoisting it into the impl
// header would rebuild all twenty engine TUs for no benefit.
//
// Answers "which tiles near this player may a roamer walk to", with an emphasis on REACHABLE
// rather than merely walkable: the flood is a connected set seeded at the anchor, so a tile three
// tiles away that needs a sixty-tile detour is correctly excluded. Conservative, never optimistic
// — a false negative costs one skipped destination, a false positive costs a stuck bot.
//
// Cross-floor comes from the portal graph rather than from the flood: zFloodPassableAt refuses
// FLOORCHANGE and TELEPORT tiles (rightly — nobody should dwell on a staircase), so the flood is
// strictly same-floor by construction and stairs have to be re-introduced deliberately.
// ============================================================================
const BotEngine::RoamRegion* BotEngine::getRoamRegion(const Position& anchor) {
	const int64_t now = OTSYS_TIME();
	const int32_t radius = std::max(4, static_cast<int32_t>(g_configManager().getNumber(BOT_ROAM_RADIUS)));
	const int32_t maxDz = std::clamp(static_cast<int32_t>(g_configManager().getNumber(BOT_ROAM_MAX_DZ)), 0, 3);
	const uint32_t budget = static_cast<uint32_t>(std::max<int64_t>(256, g_configManager().getNumber(BOT_ROAM_REGION_BUDGET)));
	const int64_t ttlMs = std::max<int64_t>(1000, g_configManager().getNumber(BOT_ROAM_REGION_TTL_MS));
	const int32_t moveTiles = std::max(1, static_cast<int32_t>(g_configManager().getNumber(BOT_ROAM_REGION_MOVE_TILES)));

	// Quantize the cache key so a player taking a single step does not orphan the region. The
	// TTL alone cannot do this: at moveTiles=10 a walking anchor would otherwise mint a new key
	// every step and never reuse a flood, which is exactly the case the cache exists for.
	const Position centre(static_cast<uint16_t>(anchor.x / moveTiles * moveTiles),
	                      static_cast<uint16_t>(anchor.y / moveTiles * moveTiles), anchor.z);
	const uint64_t cacheKey = botTileKey(centre);

	auto cached = roamRegions_.find(cacheKey);
	if (cached != roamRegions_.end() && now < cached->second.expiryMs && !cached->second.dests.empty()) {
		return &cached->second;
	}

	// One COLD build per engine tick, server-wide. A region build is 1+P floods and several
	// players arriving together would otherwise stack them into a single dispatcher window --
	// the shape of stall that [VT_DEFER] exists to report.
	//
	// When the budget is spent, serve the STALE region rather than reporting failure. Terrain does
	// not move, so a few seconds of staleness costs nothing for choosing somewhere to walk —
	// whereas returning nullptr made every caller treat a routine budget collision as "the region
	// is gone" and tear the session down. Observed live: bots cycling inject -> release every few
	// seconds, each one logging region_gone.
	if (lastRoamRegionBuildTick_ == now) {
		if (cached != roamRegions_.end() && !cached->second.dests.empty()) {
			return &cached->second;
		}
		return nullptr;
	}
	lastRoamRegionBuildTick_ = now;
	if (cached != roamRegions_.end()) {
		roamRegions_.erase(cached);
	}

	const int64_t t0 = botMonoMs();
	RoamRegion region;
	region.anchor = centre;
	region.builtMs = now;
	region.expiryMs = now + ttlMs;

	// A tile is a legal roam destination if it is in the flood AND is somewhere a bot can
	// plausibly stand around. zFloodPassableAt is a strict SUBSET of the wake-safety mask, not an
	// equivalent, so the extra checks here are load-bearing rather than belt-and-braces:
	//   - house interiors flood in through openable doors, and HouseTile::queryAdd then refuses
	//     the step, so the planner routes to the door and the bot batters it;
	//   - the flood counts an openable door tile as passable, and a bot dwelling half a minute
	//     inside a doorframe is not the look this feature is for.
	auto admitTile = [&](const Position& p) -> bool {
		auto tile = g_game().map.getTile(p);
		if (!tile) return false;
		if (tile->getHouse() != nullptr) return false;
		if (const auto* items = tile->getItemList()) {
			for (const auto& item : *items) {
				if (getDoorTable().count(item->getID())) return false;
			}
		}
		return true;
	};

	auto harvest = [&](LocalReach& reach, uint8_t z) {
		const auto* cells = reach.cells();
		if (!cells) return;
		region.cells += static_cast<uint32_t>(cells->size());
		for (uint64_t k : *cells) {
			// botTileKey packs x<<24 | y<<8 | z (see the impl header); unpack rather than
			// re-deriving, so the two can never disagree about the layout.
			const uint16_t x = static_cast<uint16_t>((k >> 24) & 0xFFFF);
			const uint16_t y = static_cast<uint16_t>((k >> 8) & 0xFFFF);
			const Position p(x, y, z);
			if (botnav::zCheb(centre, p) > radius) continue;
			if (!admitTile(p)) continue;
			region.dests.push_back(p);
		}
	};

	// Flood from the QUANTIZED centre, never the raw anchor. The region cache key was quantized but
	// the flood origin was not, so a player taking a single step minted a brand-new flood origin —
	// and with portal floods riding along, that is a great deal of tile-probing per step. Measured
	// live with a moving player in Marapur: 69 cache hits against 1442 misses (4.6%), with
	// BotEngine::tick spiking to 3.9 s. Quantizing the origin lets consecutive steps share one
	// flood. LocalReach seeds from the first passable neighbour, so a centre inside a wall is
	// handled rather than fatal.
	// ...but the quantized centre is an arbitrary point, and on an island or in a cave it lands in
	// water or solid rock as often as not. LocalReach probes only the 8 immediate neighbours before
	// giving up, which is not enough: quantizing naively broke Marapur outright — a region that had
	// been yielding 876 destinations started returning nothing at all.
	//
	// So walk outward from the centre for the first passable tile. The search depends ONLY on the
	// centre, so every anchor inside the same quantization cell still derives the SAME origin and
	// the cache win survives. Falling back to the raw anchor would reintroduce the per-step misses
	// this quantization exists to remove, so that is the last resort rather than the first.
	Position floodFrom = centre;
	if (!zFloodPassableAt(centre.x, centre.y, centre.z)) {
		bool found = false;
		for (int32_t r = 1; r <= 6 && !found; ++r) {
			for (int32_t dy = -r; dy <= r && !found; ++dy) {
				for (int32_t dx = -r; dx <= r && !found; ++dx) {
					if (std::max(std::abs(dx), std::abs(dy)) != r) continue;  // ring r only
					const int32_t nx = static_cast<int32_t>(centre.x) + dx;
					const int32_t ny = static_cast<int32_t>(centre.y) + dy;
					if (nx < 1 || ny < 1 || nx > 65000 || ny > 65000) continue;
					if (!zFloodPassableAt(nx, ny, centre.z)) continue;
					floodFrom = Position(static_cast<uint16_t>(nx), static_cast<uint16_t>(ny), centre.z);
					found = true;
				}
			}
		}
		if (!found) {
			floodFrom = anchor;  // last resort: correctness over cache locality
		}
	}

	LocalReach base(floodFrom, radius, budget, &roamReachCache_, &roamReachHits_, &roamReachMisses_,
	                ROAM_FLOOD_TTL_MS, ROAM_FLOOD_CACHE_MAX);
	harvest(base, floodFrom.z);

	// Cross-floor. Only portals the planner would actually accept are admitted, because a
	// destination the planner then refuses to route to is pure fail-streak churn:
	//   - blacklisted portals are quarantined for Z_BLACKLIST_MS after a failed traversal;
	//   - a FORCED landing was never confirmed walkable, only assumed.
	if (maxDz > 0 && !zGraph_.empty()) {
		zGraph_.forEachOnFloorNear(centre.z, centre, radius, [&](uint32_t, const botnav::ZPortal& p) {
			// Tight on purpose: every admitted portal costs a whole extra flood, and the cold
			// build is the dominant per-step cost while the anchor is moving.
			if (region.portals >= ROAM_MAX_PORTAL_FLOODS) return;
			if (p.landingForced) return;
			if (std::abs(static_cast<int32_t>(p.landing.z) - static_cast<int32_t>(centre.z)) > maxDz) return;
			if (p.landing.z == centre.z) return;   // same-floor portal adds no new territory
			if (zPortalBlacklisted(p.pos)) return;
			if (!base.reachable(p.pos)) return;    // the portal must be reachable on foot from here
			region.portals++;
			LocalReach landing(p.landing, radius, budget, &roamReachCache_, &roamReachHits_,
			                   &roamReachMisses_, ROAM_FLOOD_TTL_MS, ROAM_FLOOD_CACHE_MAX);
			harvest(landing, p.landing.z);
		});
	}

	region.buildMs = botMonoMs() - t0;

	// De-duplicate: two portals landing on the same floor harvest overlapping discs.
	std::sort(region.dests.begin(), region.dests.end(), [](const Position& a, const Position& b) {
		return botTileKey(a) < botTileKey(b);
	});
	region.dests.erase(std::unique(region.dests.begin(), region.dests.end()), region.dests.end());

	if (region.dests.empty()) {
		// Cache the miss briefly anyway. Without it, an anchor standing somewhere genuinely
		// barren (a boat deck, a sealed vault) re-floods on every supervisor pass forever.
		region.expiryMs = now + ttlMs;
		roamRegions_[cacheKey] = std::move(region);
		return nullptr;
	}

	// Keyed by position, and a travelling player mints new keys forever — evict expired entries
	// rather than letting the map grow for the life of the process.
	if (roamRegions_.size() > ROAM_REGION_CACHE_MAX) {
		for (auto rit = roamRegions_.begin(); rit != roamRegions_.end();) {
			rit = (now >= rit->second.expiryMs) ? roamRegions_.erase(rit) : std::next(rit);
		}
	}
	auto [it, ok] = roamRegions_.insert_or_assign(cacheKey, std::move(region));
	return &it->second;
}
