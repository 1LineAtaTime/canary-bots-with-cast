/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_house.cpp — BOT_HOUSE_VISIT: awake bots visit bot-owned houses.
//
// An awake bot in a town rolls a chance to walk to a bot-owned house there, opens the door on the
// way, and idles at one interior tile for a few minutes — optionally greeting a hireling, standing
// at a locker, or training at an exercise dummy. When the idle window ends it rerolls its next
// activity through the ordinary reroll, so "stay a bit longer" is just the existing IDLE weight
// rather than a special case, and the walk OUT is handed to the scoped route planner because
// leaving needs the same door handling that got the bot in.
//
// SAME FLOOR ONLY. The idle tile, the locker and the dummy are all on the floor the bot walks in
// on. That is a product decision, not a limitation waiting to be lifted: it also keeps the feature
// clear of the cross-floor planner stall that currently holds botFishZBand at 0.
//
// Division of labour, following the rule fishing established:
//   * the INTERIOR INDEX (which tiles, which furniture) is harvested in bot_zgraph.cpp, riding the
//     whole-map sweep that already reads every cell — sweep code lives with the sweep;
//   * everything here is policy: which house, which tile, which activity, who claims what, and the
//     per-bot run itself.
//
// The run lives in a guid-keyed map rather than in BotState, mirroring FishingRun, because
// BotState is the ABI boundary and tuning this later should stay a .so-only rebuild.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

#include "creatures/npcs/npc.hpp"     // hireling NPCs standing in a house
#include "lua/creature/actions.hpp"   // g_actions().useItemEx — the dummy training kickoff
#include "items/bed.hpp"              // #27 BedItem (bed sleep)
#include "map/house/house.hpp"        // House::getOwner/getTownId/getEntryPosition/getDoors

namespace {

// How many houses to sample before giving up on this roll. The town's list is unordered, so a
// handful of random draws is enough to find an eligible one when any exist, and bounded when the
// town's houses are all full, all too far, or all unindexed.
constexpr int HOUSE_SAMPLES = 8;

// Chebyshev distance, the same metric every other reach cap in the engine uses.
int32_t houseCheb(const Position& a, const Position& b) {
	return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
	                std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
}

// Is this indexed tile actually stand-on-able RIGHT NOW?
//
// The interior index is a CANDIDATE set, not an authority — the same relationship the fishing
// index has with findNearbyFishingSpot. It is harvested from the BasicTile cache, which carries
// the OTBM's original furniture; a house's real contents are restored from the tile_store blob
// into LIVE tiles at world load, and an unmaterialized cell therefore reads as an empty room.
// Measured: tiles the index called idle turned out to hold restored furniture, and the planner
// correctly reported the target unreachable.
//
// Checking live here materializes only the handful of tiles of the ONE house being considered,
// which is bounded and cheap — unlike a whole-map getTile pass, which is why the harvest itself
// must stay on the cache.
// `allowAvoid` relaxes the BLOCKPATH test, and the reason is measured rather than assumed.
//
// TILESTATE_BLOCKPATH comes from the appearances protobuf `avoid` flag
// (items.cpp: `iType.blockPathFind = object.flags().avoid()`), which means "pathfinding should
// PREFER not to cross this", not "a creature cannot stand here". A comfy chair (28933) and a
// square side table (31207) declare no blocking attributes at all in items.xml -- they carry
// only `avoid`.
//
// Verified against our OWN pathfinder with `/cavebot <bot> route`: it routes ONTO a comfy chair
// (21 tiles, OK) and ONTO a side table (32 tiles, OK), crossing other furniture on the way. So
// treating BLOCKPATH as unreachable is stricter than the engine actually is, and it made a
// shrine ringed by chairs look impossible when a bot could have walked to it.
//
// Default stays false so the dummy, locker, hireling and idle modes keep their exact current
// behaviour -- this is not the change to alter those under. Shrines pass true. Relaxing it for
// dummies and lockers too is now a one-argument change at those call sites.
bool houseTileStandable(const Position& p, uint32_t houseId, bool allowAvoid = false) {
	const auto& tile = g_game().map.getTile(p);
	if (!tile || !tile->getGround()) {
		return false;
	}
	const auto& house = tile->getHouse();
	if (!house || house->getId() != houseId) {
		return false; // re-indexed, rebuilt, or simply not this house after all
	}
	if (tile->hasFlag(TILESTATE_BLOCKSOLID)
	    || (!allowAvoid && tile->hasFlag(TILESTATE_BLOCKPATH))
	    || tile->hasFlag(TILESTATE_FLOORCHANGE) || tile->hasFlag(TILESTATE_TELEPORT)) {
		return false;
	}
	return tile->getTopVisibleCreature(nullptr) == nullptr;
}

// Every tile a bot could stand on to USE this piece of furniture, checked live, all eight sides.
//
// Deliberately NOT filtered from the harvested idle list. A locker or a dummy is usable from
// whichever sides happen to be open — right, left, north, south — and that varies per house; the
// harvested list is a cache-derived approximation that drops any tile the OTBM snapshot thought was
// occupied, so intersecting with it threw away legitimate approach tiles and reported "nothing
// standable beside the locker" for furniture with a perfectly good free side. The live map is the
// authority for a question this specific, and the cost is eight getTile calls on one tile.
std::vector<Position> houseStandsAround(const Position& feature, uint32_t houseId,
                                       bool allowAvoid = false) {
	std::vector<Position> out;
	for (int32_t dx = -1; dx <= 1; ++dx) {
		for (int32_t dy = -1; dy <= 1; ++dy) {
			if (dx == 0 && dy == 0) {
				continue;
			}
			const Position p(static_cast<uint16_t>(static_cast<int32_t>(feature.x) + dx),
			                 static_cast<uint16_t>(static_cast<int32_t>(feature.y) + dy),
			                 feature.z);
			if (houseTileStandable(p, houseId, allowAvoid)) {
				out.push_back(p);
			}
		}
	}
	return out;
}

// Why a specific tile cannot be stood on. Diagnostic only — houseTileStandable is the authority
// and this mirrors it exactly, which is why the two sit next to each other.
//
// Exists because "nothing standable beside the locker" is unfalsifiable from the outside: it could
// mean walls, furniture, a creature, or the tile belonging to a neighbouring flat, and those want
// completely different responses.
const char* houseStandFailReason(const Position& p, uint32_t houseId) {
	const auto& tile = g_game().map.getTile(p);
	if (!tile) return "no-tile";
	if (!tile->getGround()) return "no-ground";
	const auto& house = tile->getHouse();
	if (!house) return "not-a-house-tile";
	if (house->getId() != houseId) return "other-house";
	if (tile->hasFlag(TILESTATE_BLOCKSOLID)) return "blocksolid";
	if (tile->hasFlag(TILESTATE_BLOCKPATH)) return "blockpath";
	if (tile->hasFlag(TILESTATE_FLOORCHANGE)) return "floorchange";
	if (tile->hasFlag(TILESTATE_TELEPORT)) return "teleport";
	if (tile->getTopVisibleCreature(nullptr) != nullptr) return "creature";
	return "OK";
}

struct HouseShrineStand {
	Position stand;
	Position shrine;
	uint8_t  kind = 0;   // SHRINE_KIND_REWARD / _IMBUING
};

// Per-(house, floor) memo for the scan below.
//
// The scan runs for every sampled house before the TABLE C roll -- the roll has to know whether the
// house HAS a shrine to offer SHRINE as a candidate -- so without a memo it was paid HOUSE_SAMPLES
// times per house pick. Measured cost of that: the processBot p95 doubled from 67ms to 134ms the day
// it shipped, and a bisect disabling house visits pulled it back to 101ms and halved the >200ms tick
// spikes. So this is not speculative hygiene.
//
// TTL rather than engine-lifetime, unlike the TOWN shrine memo, because the exposures differ in
// kind: map furniture cannot move while the engine lives, but house furniture demonstrably does --
// an owner rearranges (which is exactly how the idleTiles bug was found), BotHouseReclaim re-places
// items on restore, and tile_store is rewritten on world save. Both staleness modes are benign and
// self-correcting, so a 15-minute backstop is proportionate. The empty result is cached too, and
// that is where most of the win is: the large majority of bot houses have no shrine at all.
struct HouseShrineMemo {
	std::vector<HouseShrineStand> stands;
	int64_t builtAt = 0;
};
std::unordered_map<uint64_t, HouseShrineMemo> s_houseShrineMemo;
constexpr int64_t HOUSE_SHRINE_MEMO_TTL_MS = 900000; // 15 min

// Live scan of ONE house for shrines, returning {stand, shrine, kind}.
//
// Anchored on House::getTiles() -- the house's OWN live tile list -- and on
// houseStandsAround/houseTileStandable, which are the exact predicates the dummy and locker modes
// use. That is the whole point of this rewrite.
//
// The first version walked floor.idleTiles and probed THEIR cardinal neighbours, and it was wrong
// in a way that only showed up in the field: idleTiles comes from the map sweep, which reads the
// BasicTile cache holding the OTBM's ORIGINAL furniture. A shrine bought from the store and a
// chair the owner has since dragged aside are both invisible to it. Reported live: an operator
// cleared the furniture around a reward shrine, the tiles became genuinely standable, and this
// still refused -- because those tiles were never in idleTiles to be probed in the first place.
// bot_house.cpp says as much at the top of the file: the interior index is a candidate set, not an
// authority. Discovery of anything the owner can MOVE has to go to the live map.
//
// Cardinal stand tiles are preferred because internalCreatureTurn is 4-directional and only a
// cardinal neighbour can actually be faced. A diagonal is accepted as a fallback rather than
// refusing the shrine outright -- standing beside it looking slightly past it is much closer to
// what was asked for than walking 30 tiles to a different one.
std::vector<HouseShrineStand> houseShrineScan(uint32_t houseId, uint8_t z) {
	const int64_t t0 = botMonoMs();
	std::vector<HouseShrineStand> out;

	const auto& house = g_game().map.houses.getHouse(houseId);
	if (!house) {
		return out;
	}

	for (const auto& htile : house->getTiles()) {
		if (!htile) {
			continue;
		}
		const Position pos = htile->getPosition();
		if (pos.z != z) {
			continue;
		}
		const auto* items = htile->getItemList();
		if (!items) {
			continue;
		}
		uint8_t kind = 0;
		for (const auto& item : *items) {
			const uint16_t id = item->getID();
			for (const uint16_t r : kRewardShrineIds) if (id == r) { kind = SHRINE_KIND_REWARD; break; }
			if (!kind) for (const uint16_t i : kImbuingShrineIds) if (id == i) { kind = SHRINE_KIND_IMBUING; break; }
			if (kind) break;
		}
		if (!kind) {
			continue;
		}

		// All eight sides, live, via the same helper the dummy and locker modes use. Cardinals win;
		// a diagonal is kept only if nothing cardinal is free.
		Position best;
		bool haveBest = false, bestCardinal = false;
		for (const auto& cand : houseStandsAround(pos, houseId, /*allowAvoid=*/true)) {
			const bool cardinal = (cand.x == pos.x) != (cand.y == pos.y);
			if (!haveBest || (cardinal && !bestCardinal)) {
				best = cand;
				haveBest = true;
				bestCardinal = cardinal;
			}
			if (bestCardinal) {
				break;
			}
		}
		if (haveBest) {
			out.push_back(HouseShrineStand { best, pos, kind });
		}
	}

	if (const int64_t dt = botMonoMs() - t0; dt > 20) {
		botlog::slow(dt, "[SHRINE_HOUSESCAN_SLOW] house={} z={} hits={} {}ms",
		                houseId, z, out.size(), dt);
	}
	return out;
}

// Memo-backed entry point. Every caller goes through this; nothing calls houseShrineScan directly.
const std::vector<HouseShrineStand>& houseShrineStands(uint32_t houseId, uint8_t z) {
	const uint64_t key = (static_cast<uint64_t>(houseId) << 8) | z;
	const int64_t now = botMonoMs();
	auto it = s_houseShrineMemo.find(key);
	if (it != s_houseShrineMemo.end() && now - it->second.builtAt < HOUSE_SHRINE_MEMO_TTL_MS) {
		return it->second.stands;
	}
	auto& slot = s_houseShrineMemo[key];
	slot.stands = houseShrineScan(houseId, z);
	slot.builtAt = now;
	return slot.stands;
}

// Which tiles of a house floor a character can walk OUT of. Found in a 500-bot soak: house 3207's
// owner put an imbuing shrine on the only straight tile in front of the front door, and the visit picker
// (which only checked the stand tile itself) kept placing bots in that room; the boot warm start and the
// virtual arrival put them there directly. A flood from the house's exit position inward over LIVE tiles
// (house furniture comes from tile_store, never the OTBM cache): a solid tile is a wall unless it holds
// an openable door (getDoorTable, the planner's definition), FC and teleport tiles are walls, creatures
// do not count. 8-neighbour, like a player's own steps (Tibia has no corner rule). Only the entry's floor
// is answered: another floor of the house is "unknown" (-1), which callers treat as fine.
struct HouseExitMemo {
	std::unordered_set<uint64_t> reach; // botTileKey of the house tiles a walk out can start from
	int64_t builtAt = 0;
};
std::unordered_map<uint32_t, HouseExitMemo> s_houseExitMemo; // houseId -> entry floor
constexpr int64_t HOUSE_EXIT_MEMO_TTL_MS = 300000; // furniture moves rarely; 5 min bounds a rearrangement
constexpr size_t HOUSE_EXIT_FLOOD_MAX = 4096;      // the biggest house floor is a few hundred tiles

bool houseExitCellPassable(const Position& p, uint32_t houseId) {
	const auto& tile = g_game().map.getTile(p);
	if (!tile || !tile->getGround()) {
		return false;
	}
	const auto& house = tile->getHouse();
	if (!house || house->getId() != houseId) {
		return false;
	}
	if (tile->hasFlag(TILESTATE_FLOORCHANGE) || tile->hasFlag(TILESTATE_TELEPORT)) {
		return false;
	}
	if (!tile->hasFlag(TILESTATE_BLOCKSOLID)) {
		return true;
	}
	if (const auto* items = tile->getItemList()) {
		for (const auto& item : *items) {
			if (item && BotEngine::getDoorTable().count(item->getID())) {
				return true; // a closed door the walk opens
			}
		}
	}
	return false;
}

// 1 = a walk out exists, 0 = boxed in, -1 = unknown (not a house tile, no entry, another floor).
int32_t houseExitReach(uint32_t houseId, const Position& p) {
	const auto& house = g_game().map.houses.getHouse(houseId);
	if (!house) {
		return -1;
	}
	const Position entry = house->getEntryPosition();
	if (entry.x == 0 || entry.z != p.z) {
		return -1;
	}
	const int64_t now = OTSYS_TIME();
	auto& memo = s_houseExitMemo[houseId];
	if (memo.builtAt == 0 || now - memo.builtAt >= HOUSE_EXIT_MEMO_TTL_MS) {
		memo.reach.clear();
		memo.builtAt = now;
		std::vector<Position> queue { entry };
		std::unordered_set<uint64_t> seen { botTileKey(entry) };
		for (size_t head = 0; head < queue.size() && seen.size() < HOUSE_EXIT_FLOOD_MAX; ++head) {
			const Position cur = queue[head];
			for (int32_t dx = -1; dx <= 1; ++dx) {
				for (int32_t dy = -1; dy <= 1; ++dy) {
					if (dx == 0 && dy == 0) continue;
					const Position np(static_cast<uint16_t>(cur.x + dx), static_cast<uint16_t>(cur.y + dy), cur.z);
					if (!seen.insert(botTileKey(np)).second) continue;
					if (!houseExitCellPassable(np, houseId)) continue;
					memo.reach.insert(botTileKey(np));
					queue.push_back(np);
				}
			}
		}
	}
	return memo.reach.count(botTileKey(p)) ? 1 : 0;
}

} // namespace

// ============================================================================
// Indexes
// ============================================================================

// Which houses belong to bots, bucketed by town. Deliberately NOT part of the map sweep: this is
// an iteration over a few hundred House objects, not 18M cells, so it belongs with the feature —
// the same placement buildConjureTables uses.
//
// Rebuilt on every loadHuntData (so /cavebot reload picks up ownership changes). Ownership is
// re-checked at pick time anyway, because a house can be sold or rent-evicted between rebuilds.
void BotEngine::buildBotHouseIndex() {
	botHousesByTown_.clear();
	const auto botAcct = static_cast<uint32_t>(g_configManager().getNumber(BOT_HOUSE_ACCOUNT_ID));
	uint32_t owned = 0;
	for (const auto& [houseId, house] : g_game().map.houses.getHouses()) {
		if (!house || house->getOwner() == 0 || house->getOwnerAccountId() != botAcct) {
			continue;
		}
		botHousesByTown_[house->getTownId()].push_back(houseId);
		++owned;
	}
	botlog::debug("[HOUSE_INDEX] {} bot-owned houses across {} towns", owned, botHousesByTown_.size());

	// Loud, once, if the stock account-ownership shortcut is on: it would already hand every bot
	// HOUSE_OWNER on every bot-owned house (they share one account), ahead of this feature's own
	// check and bypassing botHouseAccessEnable entirely.
	if (g_configManager().getBoolean(HOUSE_OWNED_BY_ACCOUNT)) {
		botlog::warn("[HOUSE_INDEX] houseOwnedByAccount is TRUE — every bot already has OWNER "
		                "rights on every bot-owned house, regardless of botHouseAccessEnable");
	}
}

bool BotEngine::isBotOwnedHouse(uint32_t houseId) const {
	const auto& house = g_game().map.houses.getHouse(houseId);
	if (!house || house->getOwner() == 0) {
		return false;
	}
	const auto botAcct = static_cast<uint32_t>(g_configManager().getNumber(BOT_HOUSE_ACCOUNT_ID));
	return house->getOwnerAccountId() == botAcct;
}

// ============================================================================
// Claims
// ============================================================================
//
// Three tables, all read-filtered on expiresAt so that an exit path which somehow misses
// endHouseVisit costs a TTL rather than a permanently consumed slot. They are bookkeeping, not
// enforcement: Map::canWalkTo already gives bots FLAG_IGNOREBLOCKCREATURE on any PZ tile, and
// house tiles are PZ, so a bot can still physically arrive on a tile another creature occupies.
// What the claims buy is that two bots never CHOOSE the same spot.

bool BotEngine::isHouseTileClaimed(const Position& tile, uint32_t byGuid) const {
	const auto it = s_houseTileClaims.find(botTileKey(tile));
	return it != s_houseTileClaims.end() && it->second.expiresAt > OTSYS_TIME()
		&& it->second.guid != byGuid;
}

uint32_t BotEngine::houseOccupantCount(uint32_t houseId, uint32_t excludeGuid) const {
	const auto it = s_houseOccupants.find(houseId);
	if (it == s_houseOccupants.end()) {
		return 0;
	}
	const int64_t now = OTSYS_TIME();
	uint32_t n = 0;
	for (const auto& c : it->second) {
		if (c.expiresAt > now && c.guid != excludeGuid) {
			++n;
		}
	}
	return n;
}

void BotEngine::releaseHouseClaims(uint32_t guid) {
	std::erase_if(s_houseTileClaims, [guid](const auto& kv) { return kv.second.guid == guid; });
	for (auto it = s_houseOccupants.begin(); it != s_houseOccupants.end();) {
		std::erase_if(it->second, [guid](const HouseClaim& c) { return c.guid == guid; });
		it = it->second.empty() ? s_houseOccupants.erase(it) : std::next(it);
	}
}

// ============================================================================
// Picking a visit
// ============================================================================

// Offered to the POI roll in bot_poi.cpp. Const because it runs inside selectNextPOI's candidate
// build, which must not commit anything: the claim is taken by the caller only if the candidate
// actually wins the weighted roll.
namespace {
// #27: is there a bed at `p` a bot may lie down in -- the PILLOW half of a complete, free bed of
// this house? Same tests as BedItem::canUse minus the premium/player ones, which startBedSleep
// re-runs live against the actual body.
// The same gate the bed logout uses (botBedLogoutGate), sex-agnostic; premium is
// re-tested live by startBedSleep's stock canUse.
bool botBedUsable(const Position& p, uint32_t houseId) {
	return botBedLogoutGate(p, houseId, -1, true, nullptr);
}
} // namespace

// Every test BedItem::canUse makes (house, pillow half, complete, both halves movable, no
// sleeper, premium), plus a sleeping sprite for this sex on the pillow (and a bed-typed one on the
// foot if it has any). Both halves movable is load-bearing for the virtual bed logout:
// IOMapSerialize::loadItem re-creates every bed from tile_store and drops only a NON-movable one
// that has no sleeper, so a non-movable map bed given a sleeper would come back doubled.
// sex -1 = any (no sprite test). `why` (optional) names the first failed test.
bool botBedLogoutGate(const Position& p, uint32_t houseId, int32_t sex, bool premium, const char** why) {
	auto fail = [why](const char* w) {
		if (why) *why = w;
		return false;
	};
	const auto& tile = g_game().map.getTile(p);
	if (!tile) return fail("no_tile");
	const auto& house = tile->getHouse();
	if (!house || house->getId() != houseId) return fail("house");
	const auto bed = tile->getBedItem();
	if (!bed) return fail("no_bed");
	if (Item::items[bed->getID()].bedPart != BED_PILLOW_PART) return fail("not_pillow");
	const auto next = bed->getNextBedItem();
	if (!next || !bed->isBedComplete(next)) return fail("incomplete");
	if (bed->getSleeper() != 0 || next->getSleeper() != 0) return fail("occupied");
	if (!bed->isMovable() || !next->isMovable()) return fail("not_movable");
	if (g_configManager().getBoolean(BEDS_ONLY_PREMIUM) && !premium) return fail("premium");
	if (sex == 0 || sex == 1) {
		const uint16_t pillowTo = Item::items[bed->getID()].transformToOnUse[sex];
		if (pillowTo == 0 || Item::items[pillowTo].type != ITEM_TYPE_BED) return fail("sprite");
		const uint16_t footTo = Item::items[next->getID()].transformToOnUse[sex];
		if (footTo != 0 && Item::items[footTo].type != ITEM_TYPE_BED) return fail("sprite_foot");
	}
	if (why) *why = "ok";
	return true;
}

namespace {
// The pillow tiles of one house. House::getBeds() and House::getTiles() are both filled only
// as tiles are materialized from the map cache (mapcache.cpp addTile), and were measured empty for
// 13 of 13 houses around a Thais bot. So probe the eight neighbours of every indexed idle tile
// through Map::getTile (which materializes), the same lookup the earlier houseBedSpots uses: a usable bed
// always has a standable tile beside it, so nothing reachable is missed. Memo per house for 5 min
// (beds are furniture an owner can move; every use re-runs the live gate).
struct BedPillowMemo {
	std::vector<Position> pillows;
	int64_t builtAt = 0;
};
std::unordered_map<uint32_t, BedPillowMemo> s_bedPillowMemo;
constexpr int64_t BED_PILLOW_MEMO_TTL_MS = 300000;
} // namespace

const std::vector<Position>& BotEngine::housePillowTiles(uint32_t houseId) const {
	const int64_t now = botMonoMs();
	auto it = s_bedPillowMemo.find(houseId);
	if (it != s_bedPillowMemo.end() && now - it->second.builtAt < BED_PILLOW_MEMO_TTL_MS) {
		return it->second.pillows;
	}
	auto& slot = s_bedPillowMemo[houseId];
	slot.pillows.clear();
	slot.builtAt = now;
	const auto hit = houseInteriors_.find(houseId);
	if (hit == houseInteriors_.end()) {
		return slot.pillows;
	}
	std::unordered_set<uint64_t> seen;
	for (const auto& [z, floor] : hit->second.floors) {
		for (const auto& t : floor.idleTiles) {
			for (int dx = -1; dx <= 1; ++dx) {
				for (int dy = -1; dy <= 1; ++dy) {
					if (dx == 0 && dy == 0) continue;
					const Position bp(static_cast<uint16_t>(t.x + dx), static_cast<uint16_t>(t.y + dy), t.z);
					const uint64_t key = (static_cast<uint64_t>(bp.x) << 24) | (static_cast<uint64_t>(bp.y) << 8) | bp.z;
					if (!seen.insert(key).second) continue;
					const auto& tile = g_game().map.getTile(bp);
					if (!tile) continue;
					const auto& h = tile->getHouse();
					if (!h || h->getId() != houseId) continue;
					const auto bed = tile->getBedItem();
					if (bed && Item::items[bed->getID()].bedPart == BED_PILLOW_PART) {
						slot.pillows.push_back(bp);
					}
				}
			}
		}
	}
	return slot.pillows;
}

// Which houses a bed logout may use: bot-owned houses only (any bot's house; every bot is
// SUBOWNER of all of them through the access hook, house.cpp), the same rule as every other house
// task. Never a real player's house or an unowned one (owner decision).
bool BotEngine::bedLogoutHouseAllowed(uint32_t houseId) const {
	return isBotOwnedHouse(houseId);
}

const char* BotEngine::bedLogoutDisabledWhy() const {
	if (!g_configManager().getBoolean(BOT_HOUSE_ACCESS_ENABLE)) return "house_access_off";
	if (houseInteriors_.empty()) return "no_house_index";
	return nullptr;
}

// The nearest free bed (pillow tile + a free stand tile beside it) of an allowed house within
// BED_LOGOUT_MAX_DIST of the bot. The house entry must be on the bot's floor within reach; live
// (walking) = the bed on the bot's floor too (the house-visit walk is same-floor), virtual = any
// floor of that house. Beds come from the house's LIVE list (movable furniture restored from
// tile_store), never from the OTBM-derived idle tiles.
bool BotEngine::findBedLogoutSpot(const BotState& bot, bool live, BedLogoutSpot& out) {
	const uint64_t t0 = botMonoUs();
	std::shared_ptr<Player> player = bot.getPlayer();
	if (!player) {
		if (const auto pit = hibernationPool_.find(bot.guid); pit != hibernationPool_.end()) player = pit->second;
	}
	bool found = false;
	if (player) {
		const Position from = bot.hibernated || player->isRemoved() ? bot.currentPos : player->getPosition();
		const int32_t sex = static_cast<int32_t>(player->getSex());
		const bool premium = player->isPremium();
		const auto maxOccupants = static_cast<uint32_t>(std::max(1, livenessCfg_.houseMaxOccupants));
		int32_t bestDist = INT32_MAX;
		uint32_t ties = 0;
		for (const auto& [houseId, interior] : houseInteriors_) {
			if (interior.entry.x == 0 || interior.entry.z != from.z || houseCheb(interior.entry, from) > BED_LOGOUT_MAX_DIST) {
				continue;
			}
			if (!bedLogoutHouseAllowed(houseId) || houseOccupantCount(houseId, bot.guid) >= maxOccupants) {
				continue;
			}
			for (const Position& bp : housePillowTiles(houseId)) {
				if ((live && bp.z != from.z) || houseCheb(bp, from) > BED_LOGOUT_MAX_DIST) continue;
				if (isHouseTileClaimed(bp, bot.guid) || !botBedLogoutGate(bp, houseId, sex, premium, nullptr)) continue;
				for (const auto& stand : houseStandsAround(bp, houseId)) {
					if (isHouseTileClaimed(stand, bot.guid)) continue;
					if (houseExitReach(houseId, stand) == 0) continue; // no walk out of there
					const int32_t d = houseCheb(stand, from);
					if (d > BED_LOGOUT_MAX_DIST) continue;
					if (d < bestDist) {
						bestDist = d;
						ties = 1;
					} else if (d == bestDist) {
						if (uniform_random(1, static_cast<int32_t>(++ties)) != 1) continue; // reservoir tie-break
					} else {
						continue;
					}
					out = BedLogoutSpot { stand, bp, houseId, d };
					found = true;
				}
			}
		}
	}
	const uint64_t us = botMonoUs() - t0;
	bedLogoutStats_.scans++;
	bedLogoutStats_.scanUsSum += us;
	bedLogoutStats_.scanUsMax = std::max<uint32_t>(bedLogoutStats_.scanUsMax, static_cast<uint32_t>(std::min<uint64_t>(us, UINT32_MAX)));
	return found;
}

// Live bed logout: the same steps as `/cavebot <bot> house <id> bed` (forceHouseVisit), so the
// walk, the exact-tile arrival and the lie-down are the house visit's own; bedLogouts_ marks it
// as a logout (tickRealismTimers deactivates it once it is hibernated on the bed).
bool BotEngine::startLiveBedLogout(BotState& bot, const BedLogoutSpot& spot, bool forced) {
	auto player = bot.getPlayer();
	if (!player || bot.hibernated || isHouseVisiting(bot.guid) || bedLogouts_.count(bot.guid) > 0 || bedSleepers_.count(bot.guid) > 0) {
		return false;
	}
	HouseRun run;
	run.houseId = spot.houseId;
	run.mode = HouseMode::BED;
	run.tile = spot.stand;
	run.feature = spot.bed;
	claimHouseVisit(bot.guid, run);
	bot.walkTarget = run.tile;
	bot.hasWalkTarget = true;
	bot.currentPOI = nullptr;
	bot.pathFailCount = 0;
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;
	bot.pendingNavDest.clear();
	s_plannerWalk[bot.guid] = bot.walkTarget;
	bot.state = BotAIState::IDLE;
	visitStats_.houseStarted++;
	const bool seen = wouldBeSeenByAnchor(player->getPosition(), 0);
	bedLogouts_[bot.guid] = BedLogout { spot.bed, spot.stand, spot.houseId, OTSYS_TIME(), spot.dist, seen, forced };
	bedLogoutStats_.walkStarts++;
	botlog::debug("[BOT_POP] bed-walk start bot='{}' guid={} house={} bed={},{},{} dist={} seen={}{}", bot.name, bot.guid,
		spot.houseId, spot.bed.x, spot.bed.y, spot.bed.z, spot.dist, seen ? 1 : 0, forced ? " why=forced" : "");
	return true;
}

// `/cavebot <bot> bedlogout`: diagnosis only (no acceptance item rests on it). Runs the same code for
// one bot: live if awake, virtual if hibernated (unseen bed only), no roll.
std::string BotEngine::forceBedLogout(BotState& bot) {
	if (!bot.active) return "bedlogout: bot is not active";
	if (bedLogouts_.count(bot.guid) > 0) return "bedlogout: already pending";
	if (const char* why = bedLogoutDisabledWhy()) return fmt::format("bedlogout: disabled ({})", why);
	if (const char* held = bedLogoutHeldBy(bot)) return fmt::format("bedlogout: held ({})", held);
	if (!canDeactivateNow(bot)) return "bedlogout: not between tasks (IDLE/DWELLING) or held by guild assist";
	const bool live = !bot.hibernated;
	BedLogoutSpot spot;
	if (!findBedLogoutSpot(bot, live, spot)) {
		// Why: houses in reach and the first failed test of every pillow bed in them.
		std::shared_ptr<Player> player = bot.getPlayer();
		if (!player) {
			if (const auto pit = hibernationPool_.find(bot.guid); pit != hibernationPool_.end()) player = pit->second;
		}
		const Position from = bot.currentPos;
		uint32_t housesNear = 0, housesAllowed = 0, beds = 0, noStand = 0;
		std::map<std::string, uint32_t> why;
		for (const auto& [houseId, interior] : houseInteriors_) {
			if (interior.entry.x == 0 || interior.entry.z != from.z || houseCheb(interior.entry, from) > BED_LOGOUT_MAX_DIST) continue;
			housesNear++;
			if (!bedLogoutHouseAllowed(houseId)) continue;
			housesAllowed++;
			for (const Position& bp : housePillowTiles(houseId)) {
				beds++;
				const char* w = nullptr;
				if (!botBedLogoutGate(bp, houseId, player ? static_cast<int32_t>(player->getSex()) : -1,
				        player ? player->isPremium() : true, &w)) {
					why[w]++;
				} else if (houseStandsAround(bp, houseId).empty()) {
					noStand++;
				}
			}
		}
		std::string ws;
		for (const auto& [k, v] : why) ws += fmt::format(" {}={}", k, v);
		return fmt::format("bedlogout: no free bed of a bot-owned house within {} tiles of ({},{},{}): housesNear={} allowed={} "
			"pillowBeds={} noStand={} gate:{}", BED_LOGOUT_MAX_DIST, from.x, from.y, from.z, housesNear, housesAllowed, beds, noStand, ws);
	}
	if (live) {
		if (isHouseVisiting(bot.guid)) endHouseVisit(bot.guid, "bed_logout_forced");
		return startLiveBedLogout(bot, spot, true)
			? fmt::format("bedlogout: walking to house {} bed ({},{},{}) dist={}", spot.houseId, spot.bed.x, spot.bed.y, spot.bed.z, spot.dist)
			: "bedlogout: could not start the walk";
	}
	return virtualBedLogout(bot, spot, "forced")
		? fmt::format("bedlogout: asleep (virtual) in house {} bed ({},{},{})", spot.houseId, spot.bed.x, spot.bed.y, spot.bed.z)
		: "bedlogout: virtual bed logout refused (see journal)";
}

// #27: every {stand tile, pillow tile} pair on one floor of a house: a free bed with a free,
// standable tile next to it (any of the eight sides -- using an item works diagonally).
std::vector<std::pair<Position, Position>> BotEngine::houseBedSpots(const std::vector<Position>& idleTiles,
	uint32_t houseId, uint32_t guid) const {
	std::vector<std::pair<Position, Position>> beds;
	for (const auto& t : idleTiles) {
		if (isHouseTileClaimed(t, guid) || !houseTileStandable(t, houseId)) continue;
		if (houseExitReach(houseId, t) == 0) continue; // a bed in a room nobody walks out of
		for (int dx = -1; dx <= 1; ++dx) {
			for (int dy = -1; dy <= 1; ++dy) {
				if (dx == 0 && dy == 0) continue;
				const Position bp(static_cast<uint16_t>(t.x + dx), static_cast<uint16_t>(t.y + dy), t.z);
				if (!botBedUsable(bp, houseId) || isHouseTileClaimed(bp, guid)) continue;
				beds.emplace_back(t, bp);
			}
		}
	}
	return beds;
}

bool BotEngine::pickHouseVisit(const BotState& bot, HouseRun& out) const {
	// The town the bot is physically standing in, not its home town — bots roam, and visiting a
	// house where you actually are is both achievable and more realistic. Same idiom as the NPC
	// visit's town resolution.
	uint32_t townId = findNearestTown(bot.currentPos);
	auto tit = botHousesByTown_.find(townId);
	if (tit == botHousesByTown_.end()) {
		tit = botHousesByTown_.find(bot.townId);
	}
	if (tit == botHousesByTown_.end() || tit->second.empty()) {
		return false;
	}

	const auto& ids = tit->second;
	const int32_t maxDist = livenessCfg_.houseMaxDist;
	const auto maxOccupants = static_cast<uint32_t>(std::max(1, livenessCfg_.houseMaxOccupants));

	for (int attempt = 0; attempt < HOUSE_SAMPLES; ++attempt) {
		const uint32_t houseId = ids[uniform_random(0, static_cast<int32_t>(ids.size()) - 1)];

		// Ownership can change between index rebuilds (sale, rent eviction, a player claiming a
		// bot house), and the whole grant hangs off it.
		if (!isBotOwnedHouse(houseId)) {
			continue;
		}
		if (houseOccupantCount(houseId, bot.guid) >= maxOccupants) {
			continue;
		}
		const auto hit = houseInteriors_.find(houseId);
		if (hit == houseInteriors_.end()) {
			continue;
		}
		const auto& interior = hit->second;

		// SAME FLOOR: the entry must be on the bot's own floor, and only that floor's contents are
		// ever considered. A house whose door is on another level is simply not offered.
		if (interior.entry.z != bot.currentPos.z) {
			continue;
		}
		if (houseCheb(interior.entry, bot.currentPos) > maxDist) {
			continue;
		}
		const auto fit = interior.floors.find(bot.currentPos.z);
		if (fit == interior.floors.end() || fit->second.idleTiles.empty()) {
			continue;
		}
		const auto& floor = fit->second;

		// Pick the activity first, then the tile it implies — a dummy visit wants to stand beside
		// the dummy, not at a random spot with a dummy elsewhere in the room.
		HouseRun run;
		run.houseId = houseId;
		run.mode = HouseMode::IDLE;

		// BOT_ACTIVITY_PCT TABLE C. Hirelings are resolved LIVE, never cached: they are NPCs
		// the owner can dismiss or move, so a cached position goes stale in a way tiles do not.
		std::vector<std::pair<Position, std::string>> hirelings;
		for (const auto& t : floor.idleTiles) {
			const auto& tile = g_game().map.getTile(t);
			if (!tile) {
				continue;
			}
			if (const auto& npc = tile->getTopVisibleCreature(nullptr); npc && npc->getNpc()) {
				hirelings.emplace_back(t, npc->getName());
			}
		}

		// Shrines are resolved LIVE for a harder reason than hirelings: they CANNOT be cached.
		// floor.*Tiles come from the map sweep, which reads the BasicTile cache holding the OTBM's
		// ORIGINAL furniture -- and every shrine in a bot house was bought from the store and
		// restored at runtime from tile_store, so it has never existed in the OTBM. Extending
		// buildHouseInteriorIndex to harvest shrines would cost a ZCACHE_VERSION bump and return
		// zero rows. (This is the same blind spot that made an OTBM-derived shrine id list miss
		// ~90% of the world's shrines; see kRewardShrineIds in bot_engine_impl.hpp.)
		//
		// So: walk this floor's idle tiles -- which ARE reliable, being ground -- and look at each
		// one's four cardinal neighbours for a shrine item. The idle tile that finds one IS the
		// stand tile, already known standable, and cardinal because internalCreatureTurn is
		// 4-directional and a bot cannot face a shrine diagonally.
		const auto& shrineStands = houseShrineStands(houseId, bot.currentPos.z);

		// Weighted over what this house ACTUALLY HAS, exactly as selectNextPOI rolls over the
		// candidates a town actually has. Most houses have no dummy and no hireling, so the
		// realised split differs from the configured one -- `/cavebot activity` is where that
		// gap is visible. IDLE is always a candidate, so the roll can never come up empty.
		//
		// Replaces a single "do something?" chance followed by a hardcoded UNIFORM pick between
		// the three features, which gave no way to prefer dummy training over locker use.
		std::vector<HouseMode> modes;
		std::vector<int32_t> weights;
		modes.push_back(HouseMode::IDLE);
		weights.push_back(std::max(0, livenessCfg_.houseIdlePct));
		if (!hirelings.empty()) {
			modes.push_back(HouseMode::HIRELING);
			weights.push_back(std::max(0, livenessCfg_.houseHirelingPct));
		}
		if (!floor.dummyTiles.empty()) {
			modes.push_back(HouseMode::DUMMY);
			weights.push_back(std::max(0, livenessCfg_.houseDummyPct));
		}
		if (!floor.lockerTiles.empty()) {
			modes.push_back(HouseMode::LOCKER);
			weights.push_back(std::max(0, livenessCfg_.houseLockerPct));
		}
		if (!shrineStands.empty()) {
			modes.push_back(HouseMode::SHRINE);
			weights.push_back(std::max(0, livenessCfg_.houseShrinePct));
		}

		int32_t wTotal = 0;
		for (int32_t w : weights) wTotal += w;
		HouseMode want = HouseMode::IDLE;
		if (wTotal > 0) {
			int32_t r = uniform_random(1, wTotal);
			for (size_t mi = 0; mi < modes.size(); ++mi) {
				r -= weights[mi];
				if (r <= 0) { want = modes[mi]; break; }
			}
		}

		// #27 bed sleep. Rolled on top of TABLE C (not a row of it, so its sum-to-100 contract is
		// untouched): a visit that hits goes to bed if this floor has a free, complete bed with a
		// free tile beside it. Live scan, like hirelings and shrines -- beds are house furniture
		// restored from tile_store and can be moved, so the OTBM sweep cannot be trusted with them.
		if (livenessCfg_.bedSleepPct > 0 && uniform_random(1, 100) <= livenessCfg_.bedSleepPct) {
			const auto beds = houseBedSpots(floor.idleTiles, houseId, bot.guid);
			if (!beds.empty()) {
				const auto& pick = beds[uniform_random(0, static_cast<int32_t>(beds.size()) - 1)];
				run.mode = HouseMode::BED;
				run.tile = pick.first;
				run.feature = pick.second;
				out = run;
				return true;
			}
		}

		if (want == HouseMode::SHRINE) {
			// Discovery already paired every hit with its stand tile, so unlike DUMMY/LOCKER there
			// is no adjacency search to redo -- only the claim check, from a random start so two
			// bots in a house with several shrines do not converge on the same one.
			const int32_t n = static_cast<int32_t>(shrineStands.size());
			const int32_t start = uniform_random(0, n - 1);
			for (int32_t i = 0; i < n; ++i) {
				const auto& cand = shrineStands[(start + i) % n];
				if (isHouseTileClaimed(cand.stand, bot.guid)) continue;
				if (houseExitReach(houseId, cand.stand) == 0) continue; //
				run.mode = HouseMode::SHRINE;
				run.feature = cand.shrine;
				run.tile = cand.stand;
				break;
			}
		} else if (want == HouseMode::HIRELING) {
			const auto& h = hirelings[uniform_random(0, static_cast<int32_t>(hirelings.size()) - 1)];
			run.mode = HouseMode::HIRELING;
			run.feature = h.first;
			run.hirelingName = h.second;
		} else if (want == HouseMode::DUMMY || want == HouseMode::LOCKER) {
			// Try EVERY piece of that type, starting from a random one, and keep the first with a
			// free side. Picking one at random and giving up if it happened to be boxed in
			// discarded the whole house -- and with it any other locker or dummy standing free two
			// tiles away. A failure here simply leaves run.mode == IDLE, which is a legitimate
			// outcome rather than a lost visit.
			const auto& src = (want == HouseMode::DUMMY) ? floor.dummyTiles : floor.lockerTiles;
			const int32_t n = static_cast<int32_t>(src.size());
			const int32_t start = uniform_random(0, n - 1);
			for (int32_t i = 0; i < n; ++i) {
				const Position& cand = src[(start + i) % n];
				if (want == HouseMode::DUMMY && isHouseTileClaimed(cand, bot.guid)) {
					continue;
				}
				if (houseStandsAround(cand, houseId).empty()) {
					continue;
				}
				run.mode = want;
				run.feature = cand;
				break;
			}
		}

		// Where the bot actually stands. For a feature, the nearest free idle tile beside it — a
		// dummy or a locker is used from an adjacent square, and a hireling is greeted from talk
		// range. For plain idle, any free tile in the room.
		if (run.mode == HouseMode::IDLE) {
			std::vector<Position> free;
			for (const auto& t : floor.idleTiles) {
				// And only where a walk out of the house starts (the boot warm start and the
				// virtual arrival put the bot on this tile directly).
				if (!isHouseTileClaimed(t, bot.guid) && houseTileStandable(t, houseId) && houseExitReach(houseId, t) != 0) {
					free.push_back(t);
				}
			}
			if (free.empty()) {
				continue;
			}
			run.tile = free[uniform_random(0, static_cast<int32_t>(free.size()) - 1)];
		} else if (run.mode == HouseMode::SHRINE) {
			// run.tile was already fixed by discovery and must NOT go through the branch below:
			// houseStandsAround returns all EIGHT sides, and a diagonal tile cannot face a shrine
			// at all (internalCreatureTurn is 4-directional). Only re-check standability, which is
			// a live fact the harvested idle list can be stale about.
			if (!houseTileStandable(run.tile, houseId, /*allowAvoid=*/true)) {
				continue;
			}
		} else {
			// The dummy itself is claimed too, so two visitors cannot both roll DUMMY against one
			// dummy and have the second silently fail Game's hasActor() check.
			if (run.mode == HouseMode::DUMMY && isHouseTileClaimed(run.feature, bot.guid)) {
				continue;
			}
			// All eight sides, live. Which side of a locker or dummy is open varies per house, and
			// the harvested idle list — a cached approximation — was dropping perfectly good ones.
			std::vector<Position> adjacent;
			for (const auto& t : houseStandsAround(run.feature, houseId)) {
				if (!isHouseTileClaimed(t, bot.guid) && houseExitReach(houseId, t) != 0) { //
					adjacent.push_back(t);
				}
			}
			if (adjacent.empty()) {
				continue; // genuinely boxed in, or every side taken — try another house
			}
			run.tile = adjacent[uniform_random(0, static_cast<int32_t>(adjacent.size()) - 1)];
		}

		out = run;
		return true;
	}
	return false;
}

// Commit the claims the pick chose. Split from pickHouseVisit so the candidate can be OFFERED to
// the weighted roll without reserving anything — the NPC visit's offer/commit/release discipline,
// which exists because a candidate that loses the roll must not leave a reservation behind.
void BotEngine::claimHouseVisit(uint32_t guid, const HouseRun& run) {
	const int64_t expiry = OTSYS_TIME() + HOUSE_CLAIM_MS;
	s_houseTileClaims[botTileKey(run.tile)] = HouseClaim { guid, expiry };
	if (run.mode == HouseMode::DUMMY || run.mode == HouseMode::BED) {
		s_houseTileClaims[botTileKey(run.feature)] = HouseClaim { guid, expiry };
	}
	s_houseOccupants[run.houseId].push_back(HouseClaim { guid, expiry });
	s_houseRuns[guid] = run;
}

// ============================================================================
// The run
// ============================================================================

bool BotEngine::isInsideRunHouse(const BotState& bot) const {
	const auto it = s_houseRuns.find(bot.guid);
	if (it == s_houseRuns.end()) {
		return false;
	}
	const auto& tile = g_game().map.getTile(bot.currentPos);
	if (!tile) {
		return false;
	}
	const auto& house = tile->getHouse();
	return house && house->getId() == it->second.houseId;
}

// Arrival test, shared by the POI-driven visit and the forced `/cavebot house`.
//
// EXACT tile, not POI_ARRIVAL_DIST. The generic arrival tolerates three tiles, which for a house
// means "arrived" can mean standing in the street outside the front door, or three tiles from the
// dummy the bot came to use — and whichever block consumes the walk clears hasWalkTarget, so the
// bot then stands wherever it stopped for the whole idle window. Observed exactly that live before
// this existed: the bot halted two tiles out, the goto-arrival branch declared success, and the
// visit evaporated with its claims still held.
//
// Bounded by botHouseSettleSec, armed the first tick the bot is actually INSIDE the house — not at
// walk start, because the walk in is already bounded by the planner's own stale-target budget.
bool BotEngine::tryHouseArrival(BotState& bot) {
	auto it = s_houseRuns.find(bot.guid);
	if (it == s_houseRuns.end() || it->second.phase != HousePhase::APPROACH) {
		return false;
	}
	auto& run = it->second;
	const bool inside = isInsideRunHouse(bot);

	if (!inside) {
		// Still on the way. Only meaningful once the deadline has been armed, which only happens
		// inside — so before the bot ever gets in, this simply lets the walk continue.
		if (run.settleUntil != 0 && OTSYS_TIME() >= run.settleUntil) {
			endHouseVisit(bot.guid, "settle_timeout");
			bot.hasWalkTarget = false;
			// #480: the walk's city-route key goes with the walk. Left behind, it alone kept
			// doActivityReroll's busy guard closed for good (the bot stood IDLE for 3+ hours).
			bot.pendingNavDest.clear();
			bot.currentPOI = nullptr;
			clearPlannerWalk(bot.guid);
			return true;
		}
		return false;
	}

	if (run.settleUntil == 0) {
		run.settleUntil = OTSYS_TIME() + std::max(1, livenessCfg_.houseSettleSec) * 1000LL;
	}
	const bool onTile = bot.currentPos == run.tile;
	if (!onTile && OTSYS_TIME() < run.settleUntil) {
		return false; // keep closing the last few tiles; hasWalkTarget stays set
	}
	if (!onTile) {
		// Could not close the gap in time. Settle here and drop the sub-activity, which was chosen
		// for a tile the bot never reached — greeting a hireling from across the room, or swinging
		// at a dummy that is not adjacent, would both be wrong.
		castLog(bot, fmt::format("HOUSE: settle deadline at ({},{},{}) — idling here",
			bot.currentPos.x, bot.currentPos.y, bot.currentPos.z));
		run.mode = HouseMode::IDLE;
		run.tile = bot.currentPos;
	}

	startHouseVisit(bot);
	bot.hasWalkTarget = false;
	bot.pendingNavDest.clear();
	bot.currentPOI = nullptr;
	bot.pathFailCount = 0;
	bot.consecutivePOIFails = 0;
	clearPlannerWalk(bot.guid);
	return true;
}

// Begins the idle window, once the bot is standing where it meant to stand.
void BotEngine::startHouseVisit(BotState& bot) {
	auto it = s_houseRuns.find(bot.guid);
	if (it == s_houseRuns.end()) {
		return;
	}
	auto& run = it->second;
	auto player = bot.getPlayer();
	if (!player) {
		endHouseVisit(bot.guid, "no_player");
		return;
	}

	run.phase = HousePhase::IDLE;
	visitStats_.houseArrived++;
	const int32_t secs = uniform_random(std::max(1, livenessCfg_.houseIdleMinSec),
	                                    std::max(livenessCfg_.houseIdleMinSec, livenessCfg_.houseIdleMaxSec));
	run.until = OTSYS_TIME() + secs * 1000LL;

	// Hold dwellUntil past the session for the same reason startFishingRun does: doDwelling's tail
	// is the sole authority for leaving DWELLING and knows nothing about this run, so an ordinary
	// POI dwell would expire mid-visit and reroll the bot away from its own trip. endHouseVisit
	// puts it back.
	bot.dwellUntil = run.until + 5000;

	const char* modeName = "idle";
	switch (run.mode) {
		case HouseMode::HIRELING: {
			// Greet like a player who just walked in. The NPC_INTERACT waypoint type does the same
			// thing for routes; here the bot is already standing in talk range, so the greeting is
			// all that is left of it.
			static const char* kGreetings[] = { "hi", "hello", "hey", "heya" };
			const char* greet = kGreetings[uniform_random(0, 3)];
			botMoveFaceNpc(bot, player); // #198
			botSayLocal(player, greet);
			modeName = "hireling";
			break;
		}
		case HouseMode::DUMMY: {
			modeName = "dummy";
			houseStartTraining(bot, player, run);
			botlog::debug("[HOUSE_VISIT_ARRIVE] guid={} house={} mode=dummy idle={}s train={}",
			                bot.guid, run.houseId, secs, run.trainingActive ? "OK" : "FAILED");
			bot.state = BotAIState::DWELLING;
			return;
		}
		case HouseMode::LOCKER: modeName = "locker"; break;
		case HouseMode::BED: {
			// #27: lie down. On success the bed owns the bot from here (startBedSleep ends this
			// visit and hibernates the body on the bed next tick); on failure it is a plain idle.
			const uint32_t houseId = run.houseId;
			const Position bedPos = run.feature;
			if (startBedSleep(bot, bedPos, houseId, "house_visit")) {
				return;  // the visit was ended inside startBedSleep: `run` is gone
			}
			run.mode = HouseMode::IDLE;
			modeName = "idle(bed_failed)";
			break;
		}
		case HouseMode::SHRINE: {
			// The whole point of the mode: face the shrine. run.tile is a CARDINAL neighbour of
			// run.feature by construction (pickHouseVisit's discovery pairs them that way and the
			// stand-tile branch is skipped for SHRINE), so a 4-directional turn can always look
			// at it. Nothing is USED — both shrine actions are client-only.
			modeName = "shrine";
			if (auto p = bot.getPlayer()) {
				botTurn(p, shrineFacingDir(run.tile, run.feature));
			}
			break;
		}
		case HouseMode::IDLE:   modeName = "idle"; break;
	}

	botlog::debug("[HOUSE_VISIT_ARRIVE] guid={} house={} mode={} idle={}s",
	                bot.guid, run.houseId, modeName, secs);
	bot.state = BotAIState::DWELLING;
}

// Same kickoff as the Adventurer's-Stone dummy, against this house's own dummy. The weapon must be
// a real item in the bag (the Lua action checks inventory), and the dummy's stackpos must be
// resolved or STACKPOS_USETARGET picks the ground and the action silently no-ops — bot stands
// there, no swing, no training. Shared by the live arrival and the #492 wake/boot body activity.
bool BotEngine::houseStartTraining(BotState& /*bot*/, const std::shared_ptr<Player>& player, HouseRun& run) {
	if (!player) return false;
	run.trainWeaponId = kLastingExerciseIds[uniform_random(0,
		static_cast<int32_t>(std::size(kLastingExerciseIds)) - 1)];
	auto weapon = g_game().findItemOfType(player, run.trainWeaponId, true, -1);
	std::shared_ptr<Item> dummyItem;
	uint8_t stackPos = 0;
	if (const auto& dtile = g_game().map.getTile(run.feature)) {
		if (auto items = dtile->getItemList()) {
			for (const auto& i : *items) {
				if (i && i->isDummy()) { dummyItem = i; break; }
			}
		}
		if (dummyItem) {
			const int32_t sp = dtile->getThingIndex(dummyItem);
			if (sp >= 0 && sp <= 255) stackPos = static_cast<uint8_t>(sp);
		}
	}
	if (weapon && dummyItem) {
		run.trainingActive = g_actions().useItemEx(player, weapon->getPosition(),
		                                           run.feature, stackPos, weapon, false);
	}
	return run.trainingActive;
}

// Drives an active visit from doDwelling. Returns true while it owns the tick.
//
// Placed in the SAME early slot tickFishingRun occupies, ahead of the dwell-walk-target,
// locker-reroll and hasDepotTarget blocks — any of which would otherwise starve it for as long as
// that state takes to resolve, and since dwellUntil is held open a starved run would never reach
// the tail that ends it either.
bool BotEngine::tickHouseVisit(BotState& bot) {
	auto it = s_houseRuns.find(bot.guid);
	if (it == s_houseRuns.end()) {
		return false;
	}
	auto& run = it->second;

	// Displacement. Covers House::tryTransferOwnership's kickPlayer (rent eviction, auction, the
	// /house admin command), a GM teleport, and /cavebot teleport — none of which know anything
	// about this run. Only meaningful once the bot actually got inside; before that the walk is
	// still in progress and being outside is the normal state.
	if (run.phase == HousePhase::IDLE && !isInsideRunHouse(bot)) {
		endHouseVisit(bot.guid, "displaced");
		return false;
	}

	if (run.phase == HousePhase::APPROACH) {
		return false; // the walk is driven by the POI machinery until arrival
	}

	if (OTSYS_TIME() >= run.until) {
		endHouseVisit(bot.guid, "dwell_end");
		return false; // let doDwelling's tail reroll normally
	}
	return true; // idling: this run owns the tick
}

void BotEngine::stopHouseTrainingIfActive(BotState& bot) {
	const auto it = s_houseRuns.find(bot.guid);
	if (it == s_houseRuns.end() || !it->second.trainingActive) {
		return;
	}
	// The Lua exerciseTrainingEvent loop lives in the MAIN BINARY's Lua state and survives
	// dlclose/dlopen, so it has to be told to stop while the Player is still in-world — the same
	// reason stopAdvStoneTrainingIfActive exists and is called from the reload teardown.
	if (auto player = bot.getPlayer()) {
		player->setTraining(false);
	}
	it->second.trainingActive = false;
}

bool BotEngine::hibernateHouseVisit(BotState& bot) {
	auto it = s_houseRuns.find(bot.guid);
	if (it == s_houseRuns.end()) {
		return false;
	}
	auto& run = it->second;
	if (run.tile.x == 0) {
		endHouseVisit(bot.guid, "hibernate");
		return false;
	}
	// A body-bound sub-activity cannot run unseen: stop the Lua training loop while the Player is
	// still in the world. A live visit already doing its sub-activity continues as a plain idle;
	// a virtual-born one (#492) and an approach that arrives virtually below keep the rolled mode
	// as INTENT, which the next wake applies to the body (applyHouseBodyActivity).
	stopHouseTrainingIfActive(bot);
	const int64_t now = OTSYS_TIME();
	const bool approach = run.phase == HousePhase::APPROACH;
	if (!approach && !run.virtualBorn
	    && (run.mode == HouseMode::DUMMY || run.mode == HouseMode::BED || run.mode == HouseMode::HIRELING)) {
		run.mode = HouseMode::IDLE;
	}
	if (approach) {
		run.virtualBorn = true; // #492: arrived without a body -- the mode is intent from here
		// Virtual arrival: exactly what startHouseVisit would have rolled, minus the body.
		const int32_t secs = uniform_random(std::max(1, livenessCfg_.houseIdleMinSec),
		                                    std::max(livenessCfg_.houseIdleMinSec, livenessCfg_.houseIdleMaxSec));
		run.phase = HousePhase::IDLE;
		run.until = now + secs * 1000LL;
		run.settleUntil = 0;
		bot.currentPos = run.tile;
		bot.lastPos = run.tile;
		bot.currentPOI = nullptr;
		visitStats_.houseArrived++;
		visitStats_.houseArrivedVirtual++;
		botlog::debug("[HOUSE_VISIT_ARRIVE] guid={} house={} mode={} idle={}s virtual=1",
		                bot.guid, run.houseId, houseModeName(run.mode), secs);
	}
	bot.state = BotAIState::DWELLING;
	bot.dwellUntil = run.until + 5000;
	// The claims were sized for a live walk + dwell (HOUSE_CLAIM_MS); keep them at least until the
	// virtual dwell ends so no other bot is offered this tile meanwhile.
	holdHouseClaims(bot.guid, run.houseId, run.until + 60000);
	visitStats_.houseCarried++;
	botlog::debug("[HOUSE_VISIT_VIRTUAL] guid={} house={} from={} remaining={}s",
	                bot.guid, run.houseId, approach ? "approach" : "idle",
	                std::max<int64_t>(0, run.until - now) / 1000);
	return true;
}

void BotEngine::holdHouseClaims(uint32_t guid, uint32_t houseId, int64_t holdUntil) {
	for (auto& [key, c] : s_houseTileClaims) {
		if (c.guid == guid) c.expiresAt = std::max(c.expiresAt, holdUntil);
	}
	if (auto oit = s_houseOccupants.find(houseId); oit != s_houseOccupants.end()) {
		for (auto& c : oit->second) {
			if (c.guid == guid) c.expiresAt = std::max(c.expiresAt, holdUntil);
		}
	}
}

// ============================================================================
// #492 virtual house visits
// ============================================================================

const char* BotEngine::houseModeName(HouseMode m) {
	switch (m) {
		case HouseMode::IDLE: return "idle";
		case HouseMode::HIRELING: return "hireling";
		case HouseMode::DUMMY: return "dummy";
		case HouseMode::LOCKER: return "locker";
		case HouseMode::SHRINE: return "shrine";
		case HouseMode::BED: return "bed";
	}
	return "?";
}

// The arrival a hibernated bot cannot walk: hibernateHouseVisit's approach branch, minus the
// downgrade. Called with the claims already taken (selectNextPOI's offer, or bootWarmHouse).
bool BotEngine::virtualHouseArrive(BotState& bot, const char* why, int32_t remainingPct) {
	auto it = s_houseRuns.find(bot.guid);
	if (it == s_houseRuns.end() || it->second.tile.x == 0) {
		return false;
	}
	auto& run = it->second;
	const int64_t now = OTSYS_TIME();
	int64_t ms = uniform_random(std::max(1, livenessCfg_.houseIdleMinSec),
	                            std::max(livenessCfg_.houseIdleMinSec, livenessCfg_.houseIdleMaxSec)) * 1000LL;
	ms = std::max<int64_t>(30000, ms * std::clamp(remainingPct, 1, 100) / 100);
	run.phase = HousePhase::IDLE;
	run.until = now + ms;
	run.settleUntil = 0;
	run.virtualBorn = true;
	run.trainingActive = false;
	bot.currentPos = run.tile;
	bot.lastPos = run.tile;
	bot.currentPOI = nullptr;
	bot.hasWalkTarget = false;
	bot.pendingNavDest.clear();
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;
	bot.state = BotAIState::DWELLING;
	bot.dwellUntil = run.until + 5000;
	holdHouseClaims(bot.guid, run.houseId, run.until + 60000);
	visitStats_.houseArrived++; // houseStarted: selectNextPOI's commit, or bootWarmHouse
	visitStats_.houseArrivedVirtual++;
	const bool boot = std::strcmp(why, "boot") == 0;
	vhouse5m_.starts++;
	if (boot) vhouse5m_.bootStarts++;
	uint32_t townId = 0;
	if (const auto& tile = g_game().map.getTile(run.tile)) {
		if (const auto& house = tile->getHouse()) townId = house->getTownId();
	}
	vhouse5m_.towns.insert(townId != 0 ? townId : bot.townId);
	botlog::debug("[VHOUSE] start bot='{}' guid={} house={} town={} mode={} secs={} tile=({},{},{}) why={}",
		bot.name, bot.guid, run.houseId, townId != 0 ? townId : bot.townId, houseModeName(run.mode), ms / 1000,
		run.tile.x, run.tile.y, run.tile.z, why);
	return true;
}

const char* BotEngine::applyHouseBodyActivity(BotState& bot, const std::shared_ptr<Player>& player, const char* why) {
	auto it = s_houseRuns.find(bot.guid);
	if (it == s_houseRuns.end() || !it->second.virtualBorn || it->second.phase != HousePhase::IDLE || !player) {
		return nullptr;
	}
	auto& run = it->second;
	const uint32_t houseId = run.houseId;
	const HouseMode mode = run.mode;
	const char* action = "idle";
	const char* note = "";
	// A body activity needs the exact tile: the dummy and the bed are used from beside them, and a
	// feature is faced from its cardinal neighbour. A wake that placed the bot elsewhere in the
	// house idles there (tickHouseVisit ends a bot placed outside as "displaced").
	if (mode != HouseMode::IDLE && mode != HouseMode::LOCKER && player->getPosition() != run.tile) {
		note = "off_tile";
	} else {
		switch (mode) {
			case HouseMode::DUMMY:
				if (houseStartTraining(bot, player, run)) {
					action = "train";
					vhouse5m_.trains++;
				} else {
					note = "train_failed";
				}
				break;
			case HouseMode::BED: {
				const Position bedPos = run.feature;
				// On success the visit is ended inside startBedSleep (`run` is gone) and the body is
				// hibernated on the bed by tickRealismTimers; bedSleepRefusesWake keeps the proximity
				// loop from waking it again until the sleep timer runs out.
				if (startBedSleep(bot, bedPos, houseId, why)) {
					action = "bed";
					vhouse5m_.beds++;
				} else {
					run.mode = HouseMode::IDLE;
					note = "bed_failed";
				}
				break;
			}
			case HouseMode::HIRELING:
			case HouseMode::SHRINE:
				// Face it, no greeting: nobody watched it walk in, so a "hi" would be spoken to a room
				// it has supposedly been standing in for minutes.
				botTurn(player, shrineFacingDir(run.tile, run.feature));
				action = "face";
				vhouse5m_.faces++;
				break;
			case HouseMode::IDLE:
			case HouseMode::LOCKER:
				break;
		}
	}
	const Position at = player->getPosition();
	botlog::debug("[VHOUSE] {} bot='{}' guid={} house={} mode={} action={}{}{} why={} at=({},{},{})",
		std::strcmp(why, "boot") == 0 ? "body" : "wake", bot.name, bot.guid, houseId, houseModeName(mode), action,
		note[0] ? " note=" : "", note, why, at.x, at.y, at.z);
	return action;
}

// #482 + #492 boot warm start, house kind: an awake fresh-boot bot (activateBot) starts part-way
// through a visit to a bot-owned house of its town. pickHouseVisit measures from where the bot
// stands (same floor, botHouseMaxDist) and a boot bot stands on its temple or depot, so the pick is
// made from a random house entry of the town instead (up to 3 entries). The body is moved with the
// activation's own rescueTeleport, the run arrives virtually (part-way: 30-100 % of the window
// left) and the body activity is applied at once: a bed sleeper lies down and is hibernated on
// the bed, a dummy visitor starts training.
bool BotEngine::bootWarmHouse(BotState& bot, const std::shared_ptr<Player>& player) {
	if (!player || livenessCfg_.houseVisitPct <= 0 || isHouseVisiting(bot.guid)) {
		return false;
	}
	const auto tit = botHousesByTown_.find(bot.townId);
	if (tit == botHousesByTown_.end() || tit->second.empty()) {
		return false;
	}
	const Position home = bot.currentPos;
	HouseRun run;
	bool picked = false;
	for (int tries = 0; tries < 3 && !picked; ++tries) {
		const uint32_t probeId = tit->second[uniform_random(0, static_cast<int32_t>(tit->second.size()) - 1)];
		const auto hit = houseInteriors_.find(probeId);
		if (hit == houseInteriors_.end() || hit->second.entry.x == 0) continue;
		bot.currentPos = hit->second.entry; // the pick's origin only; restored below
		picked = pickHouseVisit(bot, run);
		bot.currentPos = home;
	}
	if (!picked) {
		return false;
	}
	claimHouseVisit(bot.guid, run);
	if (BOT_RESCUE_TELEPORT(bot, player, run.tile, false) != RETURNVALUE_NOERROR) {
		endHouseVisit(bot.guid, "boot_tp_fail");
		return false;
	}
	bot.visitedPOIs.insert("_house_visit");
	visitStats_.houseStarted++;
	if (!virtualHouseArrive(bot, "boot", uniform_random(30, 100))) {
		endHouseVisit(bot.guid, "boot_arrive_fail");
		return false;
	}
	// A deferred rescue (a watcher at boot) jumps later; applyHouseBodyActivity then finds the body
	// off the tile and leaves it a plain idle.
	applyHouseBodyActivity(bot, player, "boot");
	return true;
}

void BotEngine::endHouseVisit(uint32_t guid, const char* reason) {
	const auto it = s_houseRuns.find(guid);
	if (it == s_houseRuns.end()) {
		return; // idempotent — every exit path may call this
	}
	const uint32_t houseId = it->second.houseId;
	if (it->second.virtualBorn) {
		vhouse5m_.ends++;
		botlog::debug("[VHOUSE] end guid={} house={} mode={} reason={}", guid, houseId,
			houseModeName(it->second.mode), reason);
	}
	const bool arrived = it->second.phase == HousePhase::IDLE;
	// A candidate that lost the POI roll never started (claimHouseVisit runs before the roll).
	if (!arrived && std::strcmp(reason, "lost_roll") != 0) visitStats_.houseCancelled++;

	if (it->second.trainingActive) {
		if (const auto idx = guidToIndex_.find(guid); idx != guidToIndex_.end()) {
			stopHouseTrainingIfActive(bots_[idx->second]);
		}
	}
	releaseHouseClaims(guid);
	s_houseRuns.erase(guid);

	// Hand the walk OUT to the scoped route planner, exactly once. Leaving needs the same door
	// handling that got the bot in, and the generic walker has none. Consumed by the next
	// doActivityReroll whatever it rolls, so it cannot survive unrelated dwell/hunt cycles.
	s_houseExitPlanner.insert(guid);

	// Put dwellUntil back to something ordinary — startHouseVisit stretched it well past a normal
	// dwell, and virtualAdvanceDwelling is a pure timer that knows nothing about this run.
	if (const auto idx = guidToIndex_.find(guid); idx != guidToIndex_.end()) {
		auto& bot = bots_[idx->second];
		if (bot.dwellUntil > OTSYS_TIME() + 60000) {
			bot.dwellUntil = OTSYS_TIME() + uniform_random(3, 8) * 1000LL;
		}
	}

	botlog::debug("[HOUSE_VISIT_END] guid={} house={} reason={} arrived={}", guid, houseId, reason, arrived ? 1 : 0);
}

// crystal #75: a bot that cannot walk out of a house (the scale wave 2026-12-15: house 3222, Port Hope, where a
// magical tree and a bamboo wall sat between the dwell tile and the door; the walk stood on (32640,32747,7)
// for 16 min per try) leaves the way any character can. House: `alana sio "character"` kicks
// that character to the front door, and "everyone can cast this on themselves" (data/scripts/spells/house/
// house_kick.lua: the caster's own name -> the house's exit position). Spoken, so a watcher sees the words.
bool BotEngine::escapeHouseBySpell(BotState& bot, const char* why) {
	auto player = bot.getPlayer();
	if (!player || bot.hibernated || player->isRemoved()) {
		return false;
	}
	const auto tile = player->getTile();
	const auto house = tile ? tile->getHouse() : nullptr;
	if (!house) {
		return false;
	}
	if (!player->listWalkDir.empty()) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	const Position from = player->getPosition();
	std::string words = fmt::format("alana sio \"{}\"", player->getName());
	const std::string said = words;
	const auto res = botSaySpell(player, words);
	if (res == TALKACTION_BREAK) {
		player->saySpell(TALKTYPE_SAY, said, false);
	}
	const Position to = player->getPosition();
	const bool moved = to != from;
	if (moved) {
		bot.currentPos = to;
		bot.lastPos = to;
	}
	botlog::debug("[HOUSE_ESCAPE] bot='{}' guid={} why={} house={} from=({},{},{}) to=({},{},{}) ok={} ret={}", bot.name, bot.guid, why,
		house->getId(), from.x, from.y, from.z, to.x, to.y, to.z, moved ? 1 : 0, static_cast<int>(res));
	castLog(bot, fmt::format("HOUSE: boxed in, '{}' -> {}", said, moved ? "out at the door" : "refused"));
	return moved;
}

// ============================================================================
// House exit guard
// ============================================================================
//
// A bot may only ever stand in a BOT-owned house, and only where it can walk out. Two ways out, both a
// player's own:
//   * hibernated (a wake about to materialise it): the virtual twin moves it to the house's exit
//     position before the body appears, so the in-view guard places it as any other wake (nobody can
//     see a hibernated bot move);
//   * awake: `alana sio "<own name>"` (house_kick.lua: everyone can cast it on themselves; the house
//     exit position), only while no real player or cast viewer sees the bot or the exit -- else it
//     waits (`how=held`) and is re-checked every HOUSE_EXIT_CHECK_MS. A refused spell (level < 8,
//     exhaust) falls back to the engine teleport, under the same unseen rule.
// A bot on another floor of a house (the entry floor is the only one the flood answers) is left alone.
uint8_t BotEngine::houseExitVerdict(const Position& p, uint32_t& outHouseId) const {
	outHouseId = 0;
	const auto& tile = g_game().map.getTile(p);
	const auto house = tile ? tile->getHouse() : nullptr;
	if (!house) {
		return HOUSE_EXIT_OK;
	}
	outHouseId = house->getId();
	if (!isBotOwnedHouse(outHouseId)) {
		return HOUSE_EXIT_FOREIGN;
	}
	return houseExitReach(outHouseId, p) == 0 ? HOUSE_EXIT_BOXED : HOUSE_EXIT_OK;
}

const char* BotEngine::houseExitReasonName(uint8_t verdict) {
	switch (verdict) {
		case HOUSE_EXIT_BOXED: return "boxed";
		case HOUSE_EXIT_FOREIGN: return "foreign";
		case HOUSE_EXIT_WEDGED: return "wedged";
		default: return "ok";
	}
}

void BotEngine::noteHouseExit(const BotState& bot, uint32_t houseId, uint8_t verdict, const char* how, const char* why,
	const Position& from, const Position& to) {
	auto& s = houseExit60s_;
	if (verdict == HOUSE_EXIT_FOREIGN) s.foreign++;
	else if (verdict == HOUSE_EXIT_WEDGED) s.wedged++;
	else s.boxed++;
	if (std::strcmp(how, "spell") == 0) s.spell++;
	else if (std::strcmp(how, "teleport") == 0) s.teleport++;
	else if (std::strcmp(how, "wake_entry") == 0) s.wakeEntry++;
	else if (std::strcmp(how, "held") == 0) s.held++;
	else s.failed++;
	houseExitTotal_++;
	if (std::strcmp(how, "held") == 0) {
		int64_t& next = houseExitHeldLogNext_[bot.guid];
		const int64_t now = OTSYS_TIME();
		if (now < next) return;
		next = now + 60000;
	}
	botlog::debug("[HOUSE_EXIT] bot='{}' guid={} house={} reason={} how={} why={} from=({},{},{}) to=({},{},{})", bot.name, bot.guid,
		houseId, houseExitReasonName(verdict), how, why, from.x, from.y, from.z, to.x, to.y, to.z);
}

// Hibernated: called at the top of wakeBot, before any landing is chosen.
void BotEngine::houseExitOnWake(BotState& bot) {
	if (!bot.hibernated || bedSleepers_.count(bot.guid) > 0 || bot.currentPos.x == 0) {
		return;
	}
	uint32_t houseId = 0;
	const uint8_t verdict = houseExitVerdict(bot.currentPos, houseId);
	if (verdict == HOUSE_EXIT_OK) {
		return;
	}
	const auto& house = g_game().map.houses.getHouse(houseId);
	const Position exitPos = house ? house->getEntryPosition() : Position();
	if (exitPos.x == 0) {
		return;
	}
	const Position from = bot.currentPos;
	endHouseVisit(bot.guid, "house_exit");
	s_houseExitPlanner.erase(bot.guid);
	bot.currentPos = exitPos;
	bot.lastPos = exitPos;
	bot.hasWalkTarget = false;
	bot.currentPOI = nullptr;
	bot.nextRerollTime = 0;
	noteHouseExit(bot, houseId, verdict, "wake_entry", "wake", from, exitPos);
}

// Awake: once per HOUSE_EXIT_CHECK_MS per bot (processBot), and at once from activateBot and from a
// [NAV_WEDGED] on a house tile. `wedged`: the walk out stood still for 13 s+ although the flood found a
// way (a disagreement between the flood and the walker): leave the same way rather than stand there.
void BotEngine::houseExitGuard(BotState& bot, const char* why, bool force, bool wedged) {
	if (bot.hibernated || bedSleepers_.count(bot.guid) > 0 || s_debugPinned.count(bot.guid) > 0
	    || pendingRescues_.count(bot.guid) > 0) {
		return;
	}
	const int64_t now = OTSYS_TIME();
	int64_t& next = houseExitNextCheck_[bot.guid];
	if (!force && now < next) {
		return;
	}
	next = now + HOUSE_EXIT_CHECK_MS;
	auto player = bot.getPlayer();
	if (!player || player->isRemoved()) {
		return;
	}
	const Position from = player->getPosition();
	uint32_t houseId = 0;
	uint8_t verdict = houseExitVerdict(from, houseId);
	if (houseId == 0) {
		houseExitStill_.erase(bot.guid);
		return;
	}
	// Standing still inside a house with no visit (and no event run) for HOUSE_EXIT_STILL_MS: whatever it
	// is trying to do, it is not getting out (a hunt route or a town walk that cannot open the house door).
	if (verdict == HOUSE_EXIT_OK && !wedged) {
		auto& st = houseExitStill_[bot.guid];
		// Only a bot that WANTS to move counts: one with a walk, a planner walk, a route or a hunt/travel to
		// do. A bot dwelling at an NPC or a POI that happens to stand on a house tile (shop houses), or on a
		// visit / event run, restarts the clock (after a dwell_end the exit planner gets its full window).
		const bool wantsToMove = bot.state != BotAIState::DWELLING
			&& (bot.hasWalkTarget || !bot.pendingNavDest.empty() || bot.followingCityRoute
		        || s_plannerWalk.count(bot.guid) > 0 || bot.state == BotAIState::HUNTING
		        || bot.state == BotAIState::TRAVELING);
		if (st.at != from || !wantsToMove || isHouseVisiting(bot.guid) || ownedByRun(bot.guid)) {
			st.at = from;
			st.since = now;
		} else if (now - st.since >= HOUSE_EXIT_STILL_MS) {
			wedged = true;
			why = "still";
		}
	}
	if (verdict == HOUSE_EXIT_OK && wedged) {
		verdict = HOUSE_EXIT_WEDGED;
	}
	if (verdict == HOUSE_EXIT_OK) {
		return;
	}
	const auto& house = g_game().map.houses.getHouse(houseId);
	const Position exitPos = house ? house->getEntryPosition() : Position();
	if (exitPos.x == 0) {
		return;
	}
	refreshAnchorsIfStale(100);
	const bool selfCam = player->getCastViewerCount() > 0;
	if (selfCam || rescueWatched(from, from, false) || rescueWatched(exitPos, from, false)) {
		noteHouseExit(bot, houseId, verdict, "held", why, from, exitPos);
		return;
	}
	endHouseVisit(bot.guid, "house_exit");
	s_houseExitPlanner.erase(bot.guid);
	const char* how = "spell";
	if (!escapeHouseBySpell(bot, why)) {
		how = BOT_RESCUE_TELEPORT(bot, player, exitPos, false) == RETURNVALUE_NOERROR ? "teleport" : "failed";
	}
	const Position to = player->getPosition();
	if (to != from) {
		bot.currentPos = to;
		bot.lastPos = to;
		syncTownIdToPos(bot);
	}
	clearPlannerWalk(bot.guid);
	bot.hasWalkTarget = false;
	bot.pendingNavDest.clear();
	bot.followingCityRoute = false;
	bot.currentPOI = nullptr;
	bot.pathFailCount = 0;
	if (bot.state == BotAIState::IDLE || bot.state == BotAIState::DWELLING) {
		bot.state = BotAIState::IDLE;
		bot.nextRerollTime = 0;
	}
	noteHouseExit(bot, houseId, verdict, how, why, from, to);
}

// The planner's walk out of a house: a bot inside house H walking to anywhere outside H first walks to
// H's exit position (a short same-floor leg, so the door BFS always finds the house door). Without it a far
// target went to the floor-hop tier, whose door search did not reach that far: the leg was built with
// 0 doors, A* could not pass the closed house door, and the bot stood there ("queued nothing").
// Unset = not applicable (not in a house, walking within it, another floor, or no walk out from here).
Position BotEngine::houseExitLegTarget(const BotState& bot, const Position& target) const {
	const auto& tile = g_game().map.getTile(bot.currentPos);
	const auto house = tile ? tile->getHouse() : nullptr;
	if (!house) {
		return {};
	}
	const Position e = house->getEntryPosition();
	if (e.x == 0 || e.z != bot.currentPos.z || e == target) {
		return {};
	}
	if (const auto& tt = g_game().map.getTile(target); tt && tt->getHouse() == house) {
		return {}; // a walk inside the house (a visit's own tile)
	}
	if (houseExitReach(house->getId(), bot.currentPos) != 1) {
		return {};
	}
	return e;
}

std::string BotEngine::houseExitSummary60s() {
	const auto& s = houseExit60s_;
	std::string out = fmt::format("[HOUSE_EXIT] 60s boxed={} foreign={} wedged={} spell={} teleport={} wakeEntry={} held={} failed={} exitLegs={} | total={} memo={}",
		s.boxed, s.foreign, s.wedged, s.spell, s.teleport, s.wakeEntry, s.held, s.failed, s.exitLegs, houseExitTotal_, s_houseExitMemo.size());
	houseExit60s_ = HouseExitStats {};
	return out;
}

// `/cavebot <bot> houseexit [x,y,z]`: the guard's verdict for the bot's tile (or a given one), no action.
std::string BotEngine::describeHouseExit(const BotState& bot, const std::string& arg) const {
	if (arg == "scan") {
		// Every indexed bot house, entry floor: how many standable harvested idle tiles have no walk out (the picker
		// skips them now). Builds every house's memo once.
		uint32_t houses = 0, tiles = 0, boxed = 0, boxedHouses = 0;
		std::string first;
		for (const auto& [houseId, interior] : houseInteriors_) {
			if (!isBotOwnedHouse(houseId) || interior.entry.x == 0) continue;
			const auto fit = interior.floors.find(interior.entry.z);
			if (fit == interior.floors.end()) continue;
			houses++;
			uint32_t hb = 0;
			for (const auto& t : fit->second.idleTiles) {
				// Only tiles a bot can stand on today (live furniture covers many harvested OTBM tiles).
				if (!houseTileStandable(t, houseId, true)) continue;
				tiles++;
				if (houseExitReach(houseId, t) == 0) {
					boxed++;
					if (hb++ == 0 && first.size() < 600) {
						first += fmt::format(" {}:({},{},{})", houseId, t.x, t.y, t.z);
					}
				}
			}
			if (hb > 0) boxedHouses++;
		}
		return fmt::format("[HOUSE_EXIT] scan houses={} idleTiles={} boxed={} boxedHouses={} first:{}", houses, tiles, boxed, boxedHouses,
			first);
	}
	Position p = bot.currentPos;
	int x = 0, y = 0, z = 0;
	if (!arg.empty() && std::sscanf(arg.c_str(), "%d,%d,%d", &x, &y, &z) == 3) {
		p = Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
	}
	uint32_t houseId = 0;
	const uint8_t verdict = houseExitVerdict(p, houseId);
	const auto& house = houseId ? g_game().map.houses.getHouse(houseId) : nullptr;
	const Position e = house ? house->getEntryPosition() : Position();
	return fmt::format("[HOUSE_EXIT] at=({},{},{}) house={} botOwned={} reach={} verdict={} exit=({},{},{})", p.x, p.y, p.z, houseId,
		houseId && isBotOwnedHouse(houseId) ? "yes" : "no", houseId ? houseExitReach(houseId, p) : -1, houseExitReasonName(verdict),
		e.x, e.y, e.z);
}

// ============================================================================
// Debug commands
// ============================================================================

std::string BotEngine::forceHouseVisit(BotState& bot, const std::string& arg) {
	if (bot.hibernated) {
		return "House visits are awake-only; this bot is hibernated.";
	}
	// Same reason as forceShrineVisit's guard: a stopped bot skips the AI state machine entirely,
	// so it would accept this command, print a destination and then never move.
	if (bot.aiPaused) {
		return "bot is STOPPED (aiPaused) — it cannot walk anywhere until `resume`.";
	}
	endHouseVisit(bot.guid, "forced_restart");

	// "<houseId> [idle|dummy|locker|hireling]" — the mode word is what makes a sub-activity
	// testable at all. Without it the dummy path is only reachable by chance, which is not a test;
	// `advstone dummy` exists for the same reason.
	std::string idArg = arg;
	std::string modeArg;
	if (const size_t sp = arg.find(' '); sp != std::string::npos) {
		idArg = arg.substr(0, sp);
		modeArg = arg.substr(sp + 1);
	}
	// `house dummy` with no id: the mode word alone. Nobody wants to look a house id up first just
	// to watch a bot train, and `/cavebot fish` sets the expectation that one word is enough. A
	// non-numeric first token is therefore a MODE, and the house is chosen by searching the bot's
	// town for one that actually has that feature on the bot's floor.
	if (!idArg.empty() && std::isdigit(static_cast<unsigned char>(idArg[0])) == 0) {
		// Re-join, do not overwrite: `house shrine reward` splits to idArg="shrine",
		// modeArg="reward", and assigning modeArg = idArg would throw the kind away and silently
		// send the bot to whichever shrine the house listed first.
		modeArg = modeArg.empty() ? idArg : idArg + " " + modeArg;
		idArg.clear();
	}

	// "shrine", "shrine reward", "shrine imbuing". 0 = either kind will do.
	uint8_t wantKind = 0;
	if (modeArg.rfind("shrine", 0) == 0) {
		const size_t ksp = modeArg.find(' ');
		if (ksp != std::string::npos) {
			const std::string k = modeArg.substr(ksp + 1);
			if (k == "reward") wantKind = SHRINE_KIND_REWARD;
			else if (k == "imbuing" || k == "imbue") wantKind = SHRINE_KIND_IMBUING;
		}
	}

	// Mode-only: find a house in this town that HAS the thing, rather than rolling until one turns
	// up. Same eligibility rules the real pick applies (bot-owned, in reach, entry on this floor,
	// not full), so what it exercises is the production path with the randomness removed.
	if (idArg.empty() && !modeArg.empty() && modeArg != "idle") {
		uint32_t townId = findNearestTown(bot.currentPos);
		auto tit = botHousesByTown_.find(townId);
		if (tit == botHousesByTown_.end()) {
			tit = botHousesByTown_.find(bot.townId);
		}
		if (tit == botHousesByTown_.end()) {
			return "No bot-owned houses in this town.";
		}
		const int32_t maxDist = livenessCfg_.houseMaxDist;
		uint32_t best = 0;
		int32_t bestDist = INT32_MAX;
		for (const uint32_t hid : tit->second) {
			const auto hit2 = houseInteriors_.find(hid);
			if (hit2 == houseInteriors_.end() || hit2->second.entry.z != bot.currentPos.z) {
				continue;
			}
			const int32_t d = houseCheb(hit2->second.entry, bot.currentPos);
			if (d > maxDist || d >= bestDist || !isBotOwnedHouse(hid)) {
				continue;
			}
			const auto fit2 = hit2->second.floors.find(bot.currentPos.z);
			if (fit2 == hit2->second.floors.end()) {
				continue;
			}
			bool has = false;
			if (modeArg == "dummy") {
				has = !fit2->second.dummyTiles.empty();
			} else if (modeArg == "locker") {
				has = !fit2->second.lockerTiles.empty();
			} else if (modeArg.rfind("shrine", 0) == 0) {
				for (const auto& c : houseShrineStands(hid, bot.currentPos.z)) {
					if (!wantKind || c.kind == wantKind) { has = true; break; }
				}
			} else if (modeArg == "bed") {
				has = !houseBedSpots(fit2->second.idleTiles, hid, bot.guid).empty();
			} else if (modeArg == "hireling") {
				for (const auto& t : fit2->second.idleTiles) {
					const auto& tile = g_game().map.getTile(t);
					if (!tile) {
						continue;
					}
					if (const auto& c = tile->getTopVisibleCreature(nullptr); c && c->getNpc()) {
						has = true;
						break;
					}
				}
			} else {
				return fmt::format("Unknown mode '{}'. Valid: idle, dummy, locker, hireling, shrine, bed.", modeArg);
			}
			if (has) {
				best = hid;
				bestDist = d;
			}
		}
		if (best == 0) {
			return fmt::format("No bot-owned house within {} tiles on z={} has a {}.",
			                   maxDist, bot.currentPos.z, modeArg);
		}
		idArg = std::to_string(best);
	}

	HouseRun run;
	if (!idArg.empty()) {
		// Explicit house id: skip the sampler entirely so a specific interior can be exercised.
		const uint32_t houseId = static_cast<uint32_t>(std::atoi(idArg.c_str()));
		const auto hit = houseInteriors_.find(houseId);
		if (hit == houseInteriors_.end()) {
			return fmt::format("House {} is not in the interior index.", houseId);
		}
		const auto fit = hit->second.floors.find(bot.currentPos.z);
		if (fit == hit->second.floors.end() || fit->second.idleTiles.empty()) {
			return fmt::format("House {} has no indexed tiles on z={} (bot's floor).",
			                   houseId, bot.currentPos.z);
		}
		run.houseId = houseId;
		run.mode = HouseMode::IDLE;
		std::vector<Position> free;
		for (const auto& t : fit->second.idleTiles) {
			if (houseTileStandable(t, houseId)) {
				free.push_back(t);
			}
		}
		if (free.empty()) {
			return fmt::format("House {} has {} indexed tiles on z={} but none is standable now "
			                   "(furniture restored from tile_store is invisible to the cached harvest).",
			                   houseId, fit->second.idleTiles.size(), bot.currentPos.z);
		}
		run.tile = free[uniform_random(0, static_cast<int32_t>(free.size()) - 1)];

		// Optional mode word. Resolve the feature from THIS floor's contents and re-aim the stand
		// tile at something adjacent to it, mirroring what pickHouseVisit does for a rolled mode.
		if (!modeArg.empty() && modeArg != "idle") {
			const auto& fl = fit->second;
			Position feature;
			bool found = false;
			// Walk EVERY piece of the requested type and keep the first with a free side.
			// Taking [0] meant one boxed-in locker failed the whole command even when the house
			// had another standing clear.
			int32_t tried = 0;
			if (modeArg == "dummy" || modeArg == "locker") {
				const auto& src = (modeArg == "dummy") ? fl.dummyTiles : fl.lockerTiles;
				tried = static_cast<int32_t>(src.size());
				for (const auto& cand : src) {
					if (houseStandsAround(cand, houseId).empty()) {
						continue;
					}
					feature = cand;
					run.mode = (modeArg == "dummy") ? HouseMode::DUMMY : HouseMode::LOCKER;
					found = true;
					break;
				}
				if (!found && tried > 0) {
					return fmt::format("House {}: all {} {}(s) on z={} are boxed in — no free tile on "
					                   "any of the eight sides.", houseId, tried, modeArg, bot.currentPos.z);
				}
			} else if (modeArg.rfind("shrine", 0) == 0) {
				// Discovery already paired each shrine with its cardinal stand tile, so unlike
				// dummy/locker there is no eight-side search to redo.
				//
				// wantKind matters: `shrine reward` delegated from the shrine command must reach
				// the REWARD shrine. Without it this took whichever shrine the scan listed first,
				// so asking for reward in a house holding both parked the bot at the imbuing one —
				// caught by physically running the command rather than by reading the code.
				const auto& stands = houseShrineStands(houseId, bot.currentPos.z);
				tried = static_cast<int32_t>(stands.size());
				for (const auto& c : stands) {
					if (wantKind && c.kind != wantKind) continue;
					if (!houseTileStandable(c.stand, houseId, /*allowAvoid=*/true)) continue;
					feature = c.shrine;
					run.tile = c.stand;
					run.mode = HouseMode::SHRINE;
					found = true;
					break;
				}
				if (!found && tried > 0) {
					return fmt::format("House {}: no reachable {}shrine on z={} ({} found, all "
					                   "blocked or of the other kind).", houseId,
					                   wantKind == SHRINE_KIND_REWARD ? "reward " :
					                   wantKind == SHRINE_KIND_IMBUING ? "imbuing " : "",
					                   bot.currentPos.z, tried);
				}
			} else if (modeArg == "bed") {
				// #27: the stand tile comes paired with its bed, like a shrine's.
				const auto beds = houseBedSpots(fl.idleTiles, houseId, bot.guid);
				if (!beds.empty()) {
					const auto& pick = beds[uniform_random(0, static_cast<int32_t>(beds.size()) - 1)];
					feature = pick.second;
					run.tile = pick.first;
					run.mode = HouseMode::BED;
					found = true;
				}
			} else if (modeArg == "hireling") {
				for (const auto& t : fl.idleTiles) {
					const auto& tile = g_game().map.getTile(t);
					if (!tile) {
						continue;
					}
					if (const auto& c = tile->getTopVisibleCreature(nullptr); c && c->getNpc()) {
						feature = t;
						run.hirelingName = c->getName();
						run.mode = HouseMode::HIRELING;
						found = true;
						break;
					}
				}
			}
			if (!found) {
				return fmt::format("House {} has no '{}' on z={}.", houseId, modeArg, bot.currentPos.z);
			}
			run.feature = feature;
			// SHRINE already fixed run.tile to a CARDINAL neighbour during discovery and must skip
			// the eight-side pick below: houseStandsAround includes diagonals, and a bot on a
			// diagonal tile cannot face the shrine at all (internalCreatureTurn is 4-directional).
			// Same carve-out as the one in pickHouseVisit, for the same reason.
			if (run.mode != HouseMode::SHRINE && run.mode != HouseMode::BED) {
				// All eight sides, live — see houseStandsAround.
				std::vector<Position> adj = houseStandsAround(feature, houseId);
				if (adj.empty()) {
					return fmt::format("House {}: nothing standable on any side of the {} at ({},{},{}).",
					                   houseId, modeArg, feature.x, feature.y, feature.z);
				}
				run.tile = adj[uniform_random(0, static_cast<int32_t>(adj.size()) - 1)];
			}
		}
	} else if (!pickHouseVisit(bot, run)) {
		return "No eligible bot-owned house on this floor within reach.";
	}

	claimHouseVisit(bot.guid, run);
	bot.walkTarget = run.tile;
	bot.hasWalkTarget = true;
	bot.currentPOI = nullptr;
	bot.pathFailCount = 0;
	bot.followingCityRoute = false;
	s_plannerWalk[bot.guid] = bot.walkTarget;
	bot.state = BotAIState::IDLE;

	const char* modeName = run.mode == HouseMode::HIRELING ? "hireling"
		: run.mode == HouseMode::DUMMY ? "dummy"
		: run.mode == HouseMode::LOCKER ? "locker"
		: run.mode == HouseMode::SHRINE ? "shrine"
		: run.mode == HouseMode::BED ? "bed" : "idle";
	visitStats_.houseStarted++;
	botlog::debug("[HOUSE_VISIT_START] guid={} house={} mode={} tile=({},{},{}) from=({},{},{}) forced",
	                bot.guid, run.houseId, modeName, run.tile.x, run.tile.y, run.tile.z,
	                bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	return fmt::format("House visit: house={} mode={} -> ({},{},{}), dist={}{}",
	                   run.houseId, modeName, run.tile.x, run.tile.y, run.tile.z,
	                   houseCheb(run.tile, bot.currentPos),
	                   run.mode == HouseMode::BED
	                       ? fmt::format(" bed=({},{},{})", run.feature.x, run.feature.y, run.feature.z) : std::string());
}

// Dumps what the harvest actually found, including every door's id and whether the engine
// classifies it key-locked. That last column is the point: the planner treats a key-locked door as
// impassable because a bot carries no keys, so if a house's real entrance uses one of those ids
// this is where it shows up — before a bot is sent to stand in front of it.
std::string BotEngine::describeHouseInterior(const BotState& bot, const std::string& arg) const {
	uint32_t houseId = 0;
	if (!arg.empty() && arg != "near") {
		houseId = static_cast<uint32_t>(std::atoi(arg.c_str()));
	} else {
		// Nearest indexed bot house to the bot, on any floor.
		int32_t best = INT32_MAX;
		for (const auto& [id, interior] : houseInteriors_) {
			const int32_t d = houseCheb(interior.entry, bot.currentPos);
			if (d < best) {
				best = d;
				houseId = id;
			}
		}
		if (houseId == 0) {
			return "House interior index is empty.";
		}
	}

	const auto hit = houseInteriors_.find(houseId);
	if (hit == houseInteriors_.end()) {
		return fmt::format("House {} is not in the interior index.", houseId);
	}
	const auto& interior = hit->second;
	const auto& house = g_game().map.houses.getHouse(houseId);

	std::string out = fmt::format(
		"House {} '{}' town={} owner={} botOwned={} entry=({},{},{}) dist={}\n",
		houseId, house ? house->getName() : "?", interior.townId,
		house ? house->getOwner() : 0, isBotOwnedHouse(houseId) ? "yes" : "NO",
		interior.entry.x, interior.entry.y, interior.entry.z,
		houseCheb(interior.entry, bot.currentPos));

	for (const auto& [z, floor] : interior.floors) {
		out += fmt::format("  z={}{}: idle={} dummies={} lockers={}\n",
		                   z, z == bot.currentPos.z ? " (bot's floor)" : "",
		                   floor.idleTiles.size(), floor.dummyTiles.size(), floor.lockerTiles.size());
		auto describeSides = [&](const char* what, const Position& f) {
			out += fmt::format("    {} ({},{},{}) stands={}\n", what, f.x, f.y, f.z,
			                   houseStandsAround(f, houseId).size());
			for (int32_t ddx = -1; ddx <= 1; ++ddx) {
				for (int32_t ddy = -1; ddy <= 1; ++ddy) {
					if (ddx == 0 && ddy == 0) {
						continue;
					}
					const Position p(static_cast<uint16_t>(static_cast<int32_t>(f.x) + ddx),
					                 static_cast<uint16_t>(static_cast<int32_t>(f.y) + ddy), f.z);
					out += fmt::format("      ({},{}) {}\n", p.x, p.y, houseStandFailReason(p, houseId));
				}
			}
		};
		for (const auto& d : floor.dummyTiles) {
			describeSides("dummy", d);
		}
		for (const auto& l : floor.lockerTiles) {
			describeSides("locker", l);
		}
	}

	// Doors come from the live House object, not the index — House::getDoors is already
	// maintained by the map, and the id + locked classification is the whole reason to look.
	if (house) {
		for (const auto& door : house->getDoors()) {
			if (!door) {
				continue;
			}
			const uint16_t id = door->getID();
			const auto pos = door->getPosition();
			// #341: house doors are refused by Door::canUse for a bot without access, and the door BFS
			// keeps out of other houses, whatever the door's kind.
			out += fmt::format("    door id={} at ({},{},{}) kind={}\n",
			                   id, pos.x, pos.y, pos.z, doorKindName(doorKind(id)));
		}
	}

	// Live hirelings on the bot's floor — never cached, since the owner can dismiss or move them.
	const auto fit = interior.floors.find(bot.currentPos.z);
	if (fit != interior.floors.end()) {
		for (const auto& t : fit->second.idleTiles) {
			const auto& tile = g_game().map.getTile(t);
			if (!tile) {
				continue;
			}
			if (const auto& c = tile->getTopVisibleCreature(nullptr); c && c->getNpc()) {
				out += fmt::format("    hireling '{}' at ({},{},{})\n", c->getName(), t.x, t.y, t.z);
			}
		}
	}

	out += fmt::format("  occupants={}/{}\n", houseOccupantCount(houseId, 0),
	                   livenessCfg_.houseMaxOccupants);
	return out;
}
