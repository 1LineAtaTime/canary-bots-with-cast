/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_placeguard.cpp -- #32 placement guards.
//
// A bot must not appear where a real player would not expect another player. Found on the Percht
// Queen quest: ambient roam injected bots into the BossLever throne room next to the player (one
// killed the quest's Warm Fire), and once the quest script moved them out the engine injected the
// next one every 1-2 s. The owner widened it to four rules, each one predicate, all reached through
// placementRefusal() so every placement path asks the same question:
//
//   BOSS      a boss / encounter zone: Lua zones named "boss.*" (every BossLever room) or "fight.*";
//             for roam also a room only a map teleport reaches (the `inview tpscan` closed rooms,
//             the Adventurer's Stone hall excepted: people do expect company there).
//   NOLOGOUT  TILESTATE_NOLOGOUT (arenas, boss and quest areas).
//   DENSE     PLACE_DENSE_MIN+ non-summon monsters within ~PLACE_DENSE_RADIUS on the same floor, so a
//             hunting player never has to /claim against a roamer (roam only: hunters belong there).
//   DAWNPORT  the Dawnport islands (towns 1-2) for a bot above level 8. On Tibia a character leaves
//             Dawnport from level 8 on and, once it chose its vocation, never returns.
//
// Paths and their rules: roam anchor (BOSS, NOLOGOUT, DENSE, tp room), roam staging + legs
// (PG_ROAM), wake landing / in-view staging / party staging / trade delivery (PG_AMBIENT), hunt picks
// (Dawnport hunts capped at level 8 at load) and the Dawnport sweep (an above-8 bot found there is
// sent to its home temple, hibernated: snapped, awake: rescue teleport).
//
// Telemetry: [PLACE_GUARD] summary every 5 min (path x reason refusals, anchor gauges, dense-scan
// cost, Dawnport evictions); [ROAM] summary gains per-reason gates. `/cavebot placeguard ...`.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"
#include "game/zones/zone.hpp"
#include "game/zones/world_areas.hpp"

namespace {
	constexpr int64_t PLACE_GUARD_SUMMARY_MS = 5 * 60 * 1000;
	constexpr int64_t PLACE_GUARD_SWEEP_MS = 10000;
	constexpr int64_t BOSS_ZONE_CHECK_MS = 30000;
	constexpr uint64_t TPROOM_SLICE_US = 2000; // per tick while the tp-room set builds

	bool isGuardZoneName(const std::string& n) {
		return n.rfind("boss.", 0) == 0 || n.rfind("fight.", 0) == 0;
	}
}

const char* BotEngine::placeWhyName(PlaceWhy w) {
	static_assert(static_cast<size_t>(PlaceWhy::COUNT) == 6, "bot_roam.cpp RoamStats guard arrays are sized 6");
	switch (w) {
		case PlaceWhy::NONE: return "none";
		case PlaceWhy::BOSS: return "boss";
		case PlaceWhy::NOLOGOUT: return "nologout";
		case PlaceWhy::DENSE: return "dense";
		case PlaceWhy::DAWNPORT: return "dawnport";
		case PlaceWhy::CITY: return "city";
		default: return "?";
	}
}

const char* BotEngine::placePathName(PlacePath p) {
	switch (p) {
		case PlacePath::ROAM_ANCHOR: return "roam_anchor";
		case PlacePath::ROAM_STAGE: return "roam_stage";
		case PlacePath::ROAM_LEG: return "roam_leg";
		case PlacePath::WAKE: return "wake";
		case PlacePath::INVIEW: return "inview";
		case PlacePath::PARTY: return "party";
		case PlacePath::TRADE: return "trade";
		case PlacePath::HUNT: return "hunt";
		case PlacePath::SWEEP: return "sweep";
		default: return "?";
	}
}

bool BotEngine::isBossZonePos(const Position& p) {
	return !bossZoneTiles_.empty() && bossZoneTiles_.count(botTileKey(p)) != 0;
}

bool BotEngine::isDawnportPos(const Position& p) const {
	if (dawnportBits_.empty()) return false;
	const int32_t x = static_cast<int32_t>(p.x) - DP_BOX_X0;
	const int32_t y = static_cast<int32_t>(p.y) - DP_BOX_Y0;
	if (x < 0 || y < 0 || x >= DP_BOX_W || y >= DP_BOX_H || p.z > 15) return false;
	const size_t bit = (static_cast<size_t>(p.z) * DP_BOX_H + static_cast<size_t>(y)) * DP_BOX_W + static_cast<size_t>(x);
	if ((bit >> 6) >= dawnportBits_.size()) return false;
	return (dawnportBits_[bit >> 6] >> (bit & 63)) & 1ULL;
}

// One spectator scan per 4x4 cell per PLACE_DENSE_TTL_MS. The scan is centred on the cell and one
// tile wider than the radius, so a tile anywhere in the cell sees roughly its own 15x15 box. Roam
// asks this for every candidate staging tile of a region; neighbouring tiles share the cell, so an
// injection costs a handful of scans, not hundreds.
bool BotEngine::isDenseSpawnPos(const Position& p) {
	const int64_t now = OTSYS_TIME();
	const uint64_t key = (static_cast<uint64_t>(p.x >> 2) << 24) | (static_cast<uint64_t>(p.y >> 2) << 4) | (p.z & 0xF);
	if (auto it = denseCache_.find(key); it != denseCache_.end() && now < it->second.untilMs) {
		return it->second.dense;
	}
	const uint64_t t0 = botMonoUs();
	const Position c(static_cast<uint16_t>((p.x & ~3) + 2), static_cast<uint16_t>((p.y & ~3) + 2), p.z);
	constexpr int32_t R = PLACE_DENSE_RADIUS + 1;
	uint32_t n = 0;
	for (const auto& m : Spectators().find<Monster>(c, false, R, R, R, R, false)) {
		if (!m || m->isRemoved() || m->getHealth() <= 0) continue;
		if (m->getPosition().z != p.z) continue;
		const auto mon = m->getMonster();
		if (!mon || mon->isSummon()) continue;
		if (++n >= PLACE_DENSE_MIN) break;
	}
	if (denseCache_.size() > 50000) denseCache_.clear();
	denseCache_[key] = DenseCell { now + PLACE_DENSE_TTL_MS, n >= PLACE_DENSE_MIN };
	denseComputes5m_++;
	denseUs5m_ += botMonoUs() - t0;
	return n >= PLACE_DENSE_MIN;
}

BotEngine::PlaceWhy BotEngine::placementRefusal(const BotState* bot, const Position& p, uint8_t rules) {
	if (p.x == 0) return PlaceWhy::NONE;
	if (bot && bot->resident) { // Only the checked tiles of its island
		return residentSet_.contains({ p.x, p.y, p.z }) ? PlaceWhy::NONE : PlaceWhy::DAWNPORT;
	}
	// Cheapest first: a level compare + bitmap, two hash lookups, a tile flag, then the cached scan.
	if ((rules & PG_DAWNPORT) && bot && bot->cachedLevel > DAWNPORT_MAX_LEVEL && isDawnportPos(p)) {
		return PlaceWhy::DAWNPORT;
	}
	if ((rules & PG_BOSS) && isBossZonePos(p)) return PlaceWhy::BOSS;
	if ((rules & PG_TPROOM) && isTpRoomPos(p)) return PlaceWhy::BOSS;
	// #71: a raster lookup (32x32 blocks) plus a handful of city boxes.
	if ((rules & PG_CITY) && citiesOnly_ && !g_worldAreas().isCity(p)) return PlaceWhy::CITY;
	if (rules & (PG_NOLOGOUT | PG_DENSE)) {
		const auto tile = g_game().map.getTile(p);
		if (!tile) return PlaceWhy::NONE;
		if ((rules & PG_NOLOGOUT) && tile->hasFlag(TILESTATE_NOLOGOUT)) return PlaceWhy::NOLOGOUT;
		if ((rules & PG_DENSE) && !tile->hasFlag(TILESTATE_PROTECTIONZONE) && isDenseSpawnPos(p)) return PlaceWhy::DENSE;
	}
	return PlaceWhy::NONE;
}

bool BotEngine::placeGuardRefuses(const BotState* bot, const Position& p, PlacePath path, uint8_t rules) {
	const PlaceWhy w = placementRefusal(bot, p, rules);
	if (w == PlaceWhy::NONE) return false;
	placeGuardCount(path, w);
	return true;
}

uint8_t BotEngine::wakePlaceRules(const BotState& bot) const {
	if (bot.isQuestBot) return PG_DAWNPORT;
	if (bot.huntScriptId > 0 && (bot.state == BotAIState::HUNTING || bot.partyHuntId > 0)) {
		for (const auto& s : huntScripts_) {
			if (s.id == bot.huntScriptId) {
				if (botScriptIsQuest(&s)) return PG_DAWNPORT;
				break;
			}
		}
		// A hunter woken on its own route: some spawns lie on no-logout ground (first soak: a level-218
		// hunter at (32602,32022,10) was sent to the Kazordoon temple, its hunt broken). A player there
		// meets other hunters too; boss rooms and Dawnport still refuse.
		return PG_BOSS | PG_DAWNPORT;
	}
	// #71: idle/dwelling bots also stay in cities; a traveller, event or party run keeps PG_AMBIENT.
	return ambientCityRuleApplies(bot) ? static_cast<uint8_t>(PG_AMBIENT | PG_CITY) : PG_AMBIENT;
}

bool BotEngine::ambientCityRuleApplies(const BotState& bot) const {
	if (bot.isQuestBot || bot.advStoneActive) return false;
	if (bot.state != BotAIState::IDLE && bot.state != BotAIState::DWELLING) return false;
	if (bot.partyHuntId > 0 || s_botToPartyHunt.count(bot.guid) || s_rvMember.count(bot.guid) || s_gangByGuid.count(bot.guid)) return false;
	if (ownedByRun(bot.guid)) return false;
	return true;
}

void BotEngine::cityAudit(PlacePath path, const Position& p) {
	if (!g_worldAreas().ready() || p.x == 0) return;
	const auto i = static_cast<size_t>(path);
	const bool out = !g_worldAreas().isCity(p);
	cityAudit5m_[i].placed++;
	cityAuditTotal_[i].placed++;
	if (out) {
		cityAudit5m_[i].outside++;
		cityAuditTotal_[i].outside++;
	}
}

bool BotEngine::avoidOutsideCityDwell(BotState& bot, const char* reason) {
	if (!citiesOnly_ || !ambientCityRuleApplies(bot) || g_worldAreas().isCity(bot.currentPos)) return false;
	const Position at = bot.currentPos;
	const BotPOI* poi = selectNextPOI(bot);
	if (!poi) {
		cityDwellNoPoi5m_++;
		cityDwellNoPoiTotal_++;
		return false;
	}
	beginPoiWalk(bot, poi);
	// #492 (as avoidUnsafeDwell): a hibernated house winner arrived at once and is DWELLING in the house.
	if (!(bot.hibernated && isVirtualHouseRun(bot.guid))) bot.state = BotAIState::IDLE;
	cityDwellRedirect5m_++;
	cityDwellRedirectTotal_++;
	const auto* area = g_worldAreas().find(at);
	botlog::debug("[PLACE_GUARD] city dwell_redirect bot='{}' reason={} pos=({},{},{}) area={} poi='{}' hib={}", bot.name, reason, at.x,
		at.y, at.z, area ? area->name : std::string("-"), poi->name, bot.hibernated ? 1 : 0);
	castLog(bot, fmt::format("CITY: not dwelling outside a city -- walking to {}", poi->name));
	return true;
}

BotEngine::PlaceWhy BotEngine::roamAnchorRefusal(uint32_t playerId, const Position& p) {
	PlaceWhy w = placementRefusal(nullptr, p, PG_BOSS | PG_TPROOM | PG_NOLOGOUT | PG_DENSE | PG_CITY);
	const int64_t now = OTSYS_TIME();
	if (w == PlaceWhy::DENSE) {
		anchorDenseUntil_[playerId] = now + PLACE_ANCHOR_DENSE_HOLD_MS;
	} else if (w == PlaceWhy::NONE && playerId != 0) {
		// Hysteresis: a hunter between two pulls is still hunting. Without the hold the anchor flips
		// eligible every time the last monster on screen dies and an injection lands mid-hunt.
		if (auto it = anchorDenseUntil_.find(playerId); it != anchorDenseUntil_.end()) {
			if (now < it->second) w = PlaceWhy::DENSE;
			else anchorDenseUntil_.erase(it);
		}
	}
	return w;
}

void BotEngine::rebuildBossZoneIndex() {
	const auto zones = Zone::getZones();
	bossZoneCount_ = zones.size();
	bossZoneTiles_.clear();
	size_t used = 0;
	for (const auto& z : zones) {
		if (!z || !isGuardZoneName(z->getName())) continue;
		used++;
		for (const auto& p : z->getPositions()) bossZoneTiles_.insert(botTileKey(p));
	}
	botlog::debug("[PLACE_GUARD] boss zone index zones={} guarded={} tiles={}", zones.size(), used, bossZoneTiles_.size());
}

void BotEngine::tickPlaceGuard(int64_t nowMs) {
	citiesOnly_ = g_configManager().getBoolean(BOT_AMBIENT_CITIES_ONLY) && g_worldAreas().ready();
	// Boss zones are registered by Lua (BossLever:register) after the engine may have loaded; zones can
	// also be created later by scripts. Re-index when the zone count changes.
	if (nowMs - bossZoneCheckMs_ >= BOSS_ZONE_CHECK_MS || bossZoneCount_ == SIZE_MAX) {
		bossZoneCheckMs_ = nowMs;
		if (Zone::getZones().size() != bossZoneCount_) rebuildBossZoneIndex();
	}
	if (!zGraph_.empty()) {
		if (dawnportBits_.empty()) buildDawnportRegion();
		if (!tpRoomBuild_.done) stepTpRoomBuild(TPROOM_SLICE_US);
	}

	// Dawnport sweep: an above-8 bot on the islands goes home. Cheap: a level compare and a bitmap
	// lookup per bot every 10 s.
	if (!dawnportBits_.empty() && nowMs - placeGuardSweepMs_ >= PLACE_GUARD_SWEEP_MS) {
		placeGuardSweepMs_ = nowMs;
		for (auto& bot : bots_) {
			if (!bot.active || bot.resident || bot.cachedLevel <= DAWNPORT_MAX_LEVEL) continue;
			const Position pos = bot.currentPos;
			if (!isDawnportPos(pos)) continue;
			if (s_debugPinned.count(bot.guid) || bot.deathPauseUntil > 0 || bot.aiPaused) continue;
			if (bot.partyHuntId > 0 || s_botToPartyHunt.count(bot.guid) || s_gangByGuid.count(bot.guid)
				|| ownedByRun(bot.guid) || pendingRescues_.count(bot.guid)) {
				placeGuardCount(PlacePath::SWEEP, PlaceWhy::DAWNPORT); // counted, retried next sweep
				continue;
			}
			auto player = bot.getPlayer();
			uint32_t home = 0;
			if (player) {
				if (auto t = player->getTown(); t && isServiceableTown(t->getID())) home = t->getID();
			}
			if (home == 0 && isServiceableTown(bot.townId)) home = bot.townId;
			if (home == 0) home = findNearestTown(pos);
			auto homeTown = home > 0 ? g_game().map.towns.getTown(home) : nullptr;
			if (!homeTown) continue;
			const Position temple = homeTown->getTemplePosition();
			if (s_roam.count(bot.guid)) endRoamSession(bot, RoamEnd::INVARIANT);
			if (bot.state == BotAIState::HUNTING) endHunt(bot);
			bot.hasWalkTarget = false;
			bot.pendingNavDest.clear();
			bot.currentPOI = nullptr;
			bot.dwellUntil = 0;
			bot.state = BotAIState::IDLE;
			const bool live = player && !bot.hibernated && !player->isRemoved();
			if (live) {
				// teleportToTemple uses the player's (DB) town: a rescue jump, hidden from watchers (#104).
				clearPlannerWalk(bot.guid);
				teleportToTemple(bot, /*rescue=*/true);
			} else {
				bot.currentPos = temple;
				bot.lastPos = temple;
				bot.townId = home;
				auto nameIt = travelTownNames_.find(home);
				bot.townName = nameIt != travelTownNames_.end() ? nameIt->second : homeTown->getName();
			}
			placeGuardCount(PlacePath::SWEEP, PlaceWhy::DAWNPORT);
			dawnportEvicted5m_++;
			botlog::debug("[PLACE_GUARD] dawnport evict bot='{}' lvl={} from=({},{},{}) to=({},{},{}) town={} hib={}", bot.name,
				bot.cachedLevel, pos.x, pos.y, pos.z, temple.x, temple.y, temple.z, home, live ? 0 : 1);
		}
	}

	if (placeGuardSummaryMs_ == 0) placeGuardSummaryMs_ = nowMs;
	if (nowMs - placeGuardSummaryMs_ >= PLACE_GUARD_SUMMARY_MS) {
		placeGuardSummaryMs_ = nowMs;
		std::string cells;
		uint32_t total = 0;
		for (size_t pa = 0; pa < static_cast<size_t>(PlacePath::COUNT); ++pa) {
			for (size_t w = 1; w < static_cast<size_t>(PlaceWhy::COUNT); ++w) {
				if (!placeGuard5m_[pa][w]) continue;
				total += placeGuard5m_[pa][w];
				cells += fmt::format(" {}.{}={}", placePathName(static_cast<PlacePath>(pa)), placeWhyName(static_cast<PlaceWhy>(w)),
					placeGuard5m_[pa][w]);
			}
		}
		botlog::debug("[PLACE_GUARD] 5m refused={}{} | anchors_now: boss={} nologout={} dense={} | dense_scans={} us={} | "
			"dawnport_evicted={} | index: bossTiles={} tpRoomTiles={}{} dawnportTiles={}",
			total, cells.empty() ? std::string(" -") : cells, anchorRefusedNow_[1], anchorRefusedNow_[2], anchorRefusedNow_[3],
			denseComputes5m_, denseUs5m_, dawnportEvicted5m_, bossZoneTiles_.size(), tpRoomTiles_.size(),
			tpRoomBuild_.done ? "" : "(building)", dawnportTiles_);
		// #71 acceptance line: accepted ambient placements and how many were outside a city area
		// (0 with botAmbientCitiesOnly on), the city refusals per path, and the anchor gauge.
		auto pa = [&](PlacePath x) { return cityAudit5m_[static_cast<size_t>(x)]; };
		auto rc = [&](PlacePath x) { return placeGuard5m_[static_cast<size_t>(x)][static_cast<size_t>(PlaceWhy::CITY)]; };
		botlog::debug("[PLACE_GUARD] 5m city on={} | placed/outside: roam_stage={}/{} roam_leg={}/{} wake={}/{} | "
			"refused city: anchor={} stage={} leg={} wake={} inview={} idle_spot={} | dwell_redirect={} no_poi={} | anchors_now eligible={} outside_city={} | index={}",
			citiesOnly_ ? 1 : 0, pa(PlacePath::ROAM_STAGE).placed, pa(PlacePath::ROAM_STAGE).outside, pa(PlacePath::ROAM_LEG).placed,
			pa(PlacePath::ROAM_LEG).outside, pa(PlacePath::WAKE).placed, pa(PlacePath::WAKE).outside, rc(PlacePath::ROAM_ANCHOR),
			rc(PlacePath::ROAM_STAGE), rc(PlacePath::ROAM_LEG), rc(PlacePath::WAKE), rc(PlacePath::INVIEW), cityPoiRefused5m_, cityDwellRedirect5m_, cityDwellNoPoi5m_, roamAnchorsNow_,
			roamAnchorsOutsideCityNow_, g_worldAreas().ready() ? fmt::format("areas={} gen={}", g_worldAreas().areaCount(), g_worldAreas().generation()) : std::string("not-built"));
		std::memset(cityAudit5m_, 0, sizeof(cityAudit5m_));
		cityDwellRedirect5m_ = 0;
		cityDwellNoPoi5m_ = 0;
		cityPoiRefused5m_ = 0;
		std::memset(placeGuard5m_, 0, sizeof(placeGuard5m_));
		denseComputes5m_ = 0;
		denseUs5m_ = 0;
		dawnportEvicted5m_ = 0;
	}
}

std::string BotEngine::placeGuardCommand(const std::string& argsIn) {
	std::string args = argsIn;
	while (!args.empty() && args.front() == ' ') args.erase(args.begin());
	if (args.empty() || args == "status") {
		std::string cells;
		for (size_t pa = 0; pa < static_cast<size_t>(PlacePath::COUNT); ++pa) {
			for (size_t w = 1; w < static_cast<size_t>(PlaceWhy::COUNT); ++w) {
				if (placeGuard5m_[pa][w]) {
					cells += fmt::format(" {}.{}={}", placePathName(static_cast<PlacePath>(pa)), placeWhyName(static_cast<PlaceWhy>(w)),
						placeGuard5m_[pa][w]);
				}
			}
		}
		return fmt::format("[PLACE_GUARD] status (since last 5m summary):{} | anchors_now boss={} nologout={} dense={} | "
			"bossTiles={} tpRoomTiles={}{} dawnportTiles={} denseCache={}",
			cells.empty() ? std::string(" -") : cells, anchorRefusedNow_[1], anchorRefusedNow_[2], anchorRefusedNow_[3],
			bossZoneTiles_.size(), tpRoomTiles_.size(), tpRoomBuild_.done ? "" : "(building)", dawnportTiles_, denseCache_.size());
	}
	if (args == "dawnport") {
		// Every active bot on the islands, awake or not, with its level: the soak acceptance check.
		uint32_t above = 0, atOrBelow = 0;
		std::string list;
		for (const auto& b : bots_) {
			if (!b.active || b.resident || !isDawnportPos(b.currentPos)) continue;
			if (b.cachedLevel > DAWNPORT_MAX_LEVEL) above++;
			else atOrBelow++;
			if (above + atOrBelow <= 30) {
				list += fmt::format("\n  {} lvl={} ({},{},{}) hib={} state={}", b.name, b.cachedLevel, b.currentPos.x, b.currentPos.y,
					b.currentPos.z, b.hibernated ? 1 : 0, botStateName(b.state));
			}
		}
		const std::string head = fmt::format("[PLACE_GUARD] dawnport bots_above8={} bots_le8={} regionTiles={}", above, atOrBelow,
			dawnportTiles_);
		botlog::debug("{}", head);
		return head + list;
	}
	if (args.rfind("at ", 0) == 0) {
		int x = 0, y = 0, z = 0, lvl = 100;
		const int n = std::sscanf(args.c_str() + 3, "%d,%d,%d %d", &x, &y, &z, &lvl);
		if (n < 3) return "usage: placeguard at <x>,<y>,<z> [level]";
		const Position p(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
		BotState probe;
		probe.cachedLevel = static_cast<uint32_t>(std::max(0, lvl));
		const auto tile = g_game().map.getTile(p);
		const auto* area = g_worldAreas().find(p);
		return fmt::format("[PLACE_GUARD] at ({},{},{}) lvl={}: roam={} ambient={} idle={} | boss={} tproom={} nologout={} dense={} dawnport={} "
			"city={} area={}",
			x, y, z, lvl, placeWhyName(placementRefusal(&probe, p, PG_ROAM)), placeWhyName(placementRefusal(&probe, p, PG_AMBIENT)),
			placeWhyName(placementRefusal(&probe, p, PG_AMBIENT | PG_CITY)),
			isBossZonePos(p) ? 1 : 0, isTpRoomPos(p) ? 1 : 0, tile && tile->hasFlag(TILESTATE_NOLOGOUT) ? 1 : 0,
			isDenseSpawnPos(p) ? 1 : 0, isDawnportPos(p) ? 1 : 0, g_worldAreas().isCity(p) ? 1 : 0,
			area ? fmt::format("{}:{}", area->subId, area->name) : std::string("-"));
	}
	if (args.rfind("scan ", 0) == 0) {
		// Test helper: which guarded tiles are in a box (counts + a sample of each kind).
		int x = 0, y = 0, z = 0, r = 20;
		if (std::sscanf(args.c_str() + 5, "%d,%d,%d %d", &x, &y, &z, &r) < 3) return "usage: placeguard scan <x>,<y>,<z> [radius<=200]";
		r = std::clamp(r, 1, 200);
		uint32_t n[5] {}, walk = 0;
		Position sample[5];
		for (int dy = -r; dy <= r; ++dy) {
			for (int dx = -r; dx <= r; ++dx) {
				const Position p(static_cast<uint16_t>(x + dx), static_cast<uint16_t>(y + dy), static_cast<uint8_t>(z));
				const auto tile = g_game().map.getTile(p);
				if (!tile || !tile->getGround()) continue;
				walk++;
				// The sample is a walkable tile (and for no-logout one outside every boss zone, so a test
				// can stand a player on it and see the nologout reason rather than boss), preferring an
				// interior one: all 8 neighbours walkable too.
				const bool walkable = !tile->hasFlag(TILESTATE_BLOCKSOLID | TILESTATE_BLOCKPATH | TILESTATE_IMMOVABLEBLOCKSOLID);
				auto interior = [&]() {
					for (int ny = -1; ny <= 1; ++ny) {
						for (int nx = -1; nx <= 1; ++nx) {
							const auto t = g_game().map.getTile(Position(static_cast<uint16_t>(p.x + nx), static_cast<uint16_t>(p.y + ny), p.z));
							if (!t || !t->getGround() || t->hasFlag(TILESTATE_BLOCKSOLID | TILESTATE_BLOCKPATH)) return false;
						}
					}
					return true;
				};
				auto hit = [&](int k) {
					n[k]++;
					if (!walkable) return;
					if (sample[k].x == 0) sample[k] = p; // first walkable hit
					// first interior hit wins; z bit 0x80 marks it (stripped when printed)
					if (!(sample[k].z & 0x80) && interior()) sample[k] = Position(p.x, p.y, static_cast<uint8_t>(p.z | 0x80));
				};
				if (isBossZonePos(p)) hit(0);
				if (isTpRoomPos(p)) hit(1);
				if (tile->hasFlag(TILESTATE_NOLOGOUT) && !isBossZonePos(p)) hit(2);
				if (isDawnportPos(p)) hit(3);
				if (!tile->hasFlag(TILESTATE_PROTECTIONZONE) && isDenseSpawnPos(p)) hit(4);
			}
		}
		auto s = [&](int k) {
			if (!n[k]) return std::string("0");
			if (sample[k].x == 0) return fmt::format("{}@unwalkable", n[k]);
			const bool in = (sample[k].z & 0x80) != 0;
			return fmt::format("{}@({},{},{}){}", n[k], sample[k].x, sample[k].y, sample[k].z & 0x7F, in ? "i" : "");
		};
		return fmt::format("[PLACE_GUARD] scan ({},{},{}) r={} tiles={} boss={} tproom={} nologout(non-boss)={} dawnport={} dense={}", x, y, z, r,
			walk, s(0), s(1), s(2), s(3), s(4));
	}
	if (args == "city" || args == "city reset") {
		// #71 soak acceptance: totals since engine load (or the last reset) + every awake ambient bot
		// standing outside a city area right now.
		if (args == "city reset") {
			std::memset(cityAuditTotal_, 0, sizeof(cityAuditTotal_));
			cityDwellRedirectTotal_ = 0;
			cityDwellNoPoiTotal_ = 0;
			cityPoiRefusedTotal_ = 0;
		}
		auto t = [&](PlacePath x) { return cityAuditTotal_[static_cast<size_t>(x)]; };
		uint32_t awake = 0, outsideNow = 0;
		std::string list;
		for (const auto& b : bots_) {
			if (!b.active || b.hibernated || !ambientCityRuleApplies(b)) continue;
			awake++;
			if (g_worldAreas().isCity(b.currentPos)) continue;
			outsideNow++;
			if (outsideNow <= 20) {
				const auto* a = g_worldAreas().find(b.currentPos);
				list += fmt::format("\n  {} ({},{},{}) state={} roam={} poi={} house={} area={}", b.name, b.currentPos.x, b.currentPos.y,
					b.currentPos.z, botStateName(b.state), s_roam.count(b.guid) ? 1 : 0, b.currentPOI ? b.currentPOI->name : std::string("-"),
					isHouseVisiting(b.guid) ? 1 : 0, a ? a->name : std::string("-"));
			}
		}
		const std::string head = fmt::format("[PLACE_GUARD] city on={} totals placed/outside: roam_stage={}/{} roam_leg={}/{} wake={}/{} | "
			"idle_spot_refused={} dwell_redirect={} no_poi={} | anchors_now eligible={} outside_city={} | awake_ambient={} outside_city_now={}",
			citiesOnly_ ? 1 : 0, t(PlacePath::ROAM_STAGE).placed, t(PlacePath::ROAM_STAGE).outside, t(PlacePath::ROAM_LEG).placed,
			t(PlacePath::ROAM_LEG).outside, t(PlacePath::WAKE).placed, t(PlacePath::WAKE).outside, cityPoiRefusedTotal_, cityDwellRedirectTotal_, cityDwellNoPoiTotal_,
			roamAnchorsNow_, roamAnchorsOutsideCityNow_, awake, outsideNow);
		botlog::debug("{}", head);
		return head + list;
	}
	if (args == "rebuild") {
		rebuildBossZoneIndex();
		return fmt::format("[PLACE_GUARD] boss zone index rebuilt: tiles={}", bossZoneTiles_.size());
	}
	return "usage: placeguard [status | dawnport | city [reset] | at <x>,<y>,<z> [level] | scan <x>,<y>,<z> [r] | rebuild]";
}
