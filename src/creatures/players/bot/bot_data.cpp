/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_data.cpp — data loading + static lookups (BOT_NAV_REALISM Phase 11 module split).
//
// Everything that reads the world/DB/config once and answers questions about it
// afterwards: hunt scripts, city POIs, NPC approach anchors, city routes, travel
// positions, equipment/imbuement/forge tables, and the route-lookup helpers
// (detectNearestPOI, findBestRouteSource, findCityRoute, startCityRoute).
//
// Originally carved out as "bot_hunt.cpp", which was a misnomer — it never held
// the hunt phase machine. Renamed when the real hunt machine got its own TU.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

#pragma GCC diagnostic ignored "-Wunused-function"

// Defined near equipBot further down; declared here because the equipment loader above it
// prints the forge-tier sanity map at load time.
static uint8_t botForgeTierForLevel(uint32_t lv);


// ============================================================================
// Hunting system (Phase 4)
// ============================================================================

void BotEngine::loadHuntData() {
	// Closed-loop verification line: fires at startup + every /cavebot reload so
	// journalctl shows the effective whole-bot limits computed from the pct keys.
	botlog::debug("[BotEngine] pct caps: density inner={} mid={} outer={}, advstone chest+dummy={} (of botPlayersOnline={})",
		pctOfBotTotal(BOT_DENSITY_CAP_INNER_LIMIT_PCT),
		pctOfBotTotal(BOT_DENSITY_CAP_MID_LIMIT_PCT),
		pctOfBotTotal(BOT_DENSITY_CAP_OUTER_LIMIT_PCT),
		pctOfBotTotal(BOT_ADV_STONE_CHEST_DUMMY_CAP_PCT),
		g_configManager().getNumber(BOT_PLAYERS_ONLINE));

	// BOT_CSV Step 5: authored data comes from data/bot/authored/ (CSV), not MySQL.
	// This is the ONLY data entry point, reached from cold boot and from /cavebot reload
	// alike (game_functions.cpp:1169), always on a freshly constructed engine (§4).
	// A failure poisons the engine (activateBot/wakeBot refuse) rather than quietly
	// running the population on nothing.
	botlog::info("[BotEngine] Loading authored bot data from {} ...", BOT_AUTHORED_DIR);
	reloadBotData();
	loadDangerZones();   // #96 learned danger zones (bot_hunt_danger)
	loadTradePrices();   // #70 trade-window reference prices (bot_market_item_prices)
	loadLfgTalk();       // #451 World Chat team-finding words/lines/limits (data/bot_chat/lfg_talk.json)
	// #78 bot guilds: bot_guilds.csv, then an ASYNC reconcile of the real guild tables (bot_guild.cpp).
	loadGuildCsv();
	startGuildReconcile();
}

std::string BotEngine::reloadBotData() {
	const int64_t t0 = botMonoMs();

	// ---- 1. parse EVERYTHING into temporaries; any BotCsvError -> zero mutation ----
	uint32_t nextId = 0;
	std::vector<HuntScript> newScripts;
	std::unordered_map<uint32_t, std::vector<BotPOI>> newPois;
	std::unordered_map<uint32_t, CityRouteGraph> newGraphs;
	std::vector<Waypoint> newAdvStone;
	std::unordered_map<uint32_t, std::vector<std::pair<Position, std::string>>> newTravelPos;
	std::unordered_map<uint32_t, std::string> newTravelNames;
	std::unordered_map<uint32_t, BotEquipment> newEquip;
	std::unordered_map<std::string, std::vector<std::pair<std::string, Position>>> newNpcTravel;
	std::unordered_map<Position, uint16_t> newGateCells; // #328 item 5
	try {
		if (!std::filesystem::is_directory(BOT_AUTHORED_DIR)) {
			// Fail LOUD, unlike the chat loader's warn-and-disable (bot_chat.cpp:38-41):
			// a missing authored dir is a wrong cwd or a botched deploy, never a
			// legitimate empty state. The canary process cwd is /home/tibia/canary.
			throw BotCsvError { BOT_AUTHORED_DIR, 0, 0,
				"authored data directory missing (cwd must be the server root)" };
		}
		nextId = loadMetaCsv();
		loadHuntScriptsCsv(newScripts, nextId);
		loadCityPOIsCsv(newPois);
		loadCityRoutesCsv(newGraphs, newAdvStone);
		loadTravelPositionsCsv(newTravelPos, newTravelNames);
		loadNpcTravelKeywordsCsv(newNpcTravel);
		loadGateCellsCsv(newGateCells);
		loadEquipmentCsv(newEquip);
	} catch (const BotCsvError& e) {
		const std::string err = e.format();
		lastFailedDataLoadMs_ = OTSYS_TIME();
		lastDataLoadError_ = err;
		// There is no "serve the previous data" branch: the old engine was already
		// destroyed before this ran (§4). A bad file poisons the engine — loud, and
		// recoverable by fixing the file and running /cavebot reload again. The offline
		// validate.py (§8) and the optional csvcheck pre-flight (§4.1) keep it rare.
		dataPoisoned_ = true;
		dataPoisonReason_ = err;
		botlog::error("[BOT_CSV] LOAD FAILED — refusing ALL bot activation until the "
			"file is fixed and /cavebot reload is run again. {}", err);
		return fmt::format("LOAD FAILED — bot activation refused. {}", err);
	}

	// ---- 2. COMMIT (nothing to guard: the members are empty, the engine is new) ----
	// currentPOI is the only raw pointer into this storage. Today this loop is a NO-OP:
	// bots_ is empty here, because the engine is freshly constructed at every call site
	// (§4) — which is exactly why requirement 3 removed the use-after-free hazard rather
	// than defending against it. Kept as insurance so that if anyone ever adds an
	// in-place reload path, the dangling-pointer SIGSEGV is already prevented.
	uint32_t poiCleared = 0;
	for (auto& b : bots_) {
		if (b.currentPOI != nullptr) {
			b.currentPOI = nullptr;
			poiCleared++;
		}
	}
	// Reload drops every in-flight ice-fishing session; the waypoint data behind them is
	// about to be replaced. (Moved here from the old loadHuntData head — the commit point
	// is where it belongs: a FAILED load must not drop sessions.)
	iceFishing_.clear();
	std::swap(huntScripts_, newScripts);
	std::swap(cityPOIs_, newPois);
	std::swap(cityRouteGraphs_, newGraphs);
	std::swap(adventurerStoneRoute_, newAdvStone);
	std::swap(travelPositions_, newTravelPos);
	std::swap(travelTownNames_, newTravelNames);
	std::swap(npcTravelKeywords_, newNpcTravel);
	std::swap(gateCellLevel_, newGateCells);
	huntGateLevel_.clear(); // refilled by buildLevelGate (doors) and applyHuntGateCells (cells)
	std::swap(equipmentData_, newEquip);
	nextScriptId_ = nextId;

	// ---- 3. derived builders — the same set and order as the old loadHuntData tail.
	// Nothing holds raw pointers into these; buildZPortalGraph is a cache hit when the
	// map is unchanged. In-flight huntScriptIds are NOT revalidated here: every lookup
	// is a linear scan and the existing "script vanished -> abort/reroll" branches
	// handle staleness (audited — see bot_reloaddata_and_panicreset.md A.3).
	// BOT_ROUTE_SPLICE: clear then rebuild against the routes just swapped in. reloadBotData only
	// ever runs on a freshly constructed engine, so these are already empty -- this is insurance
	// against anyone adding an in-place reload path later, the same reasoning as the currentPOI
	// sweep above.
	routeSpliceCache_.clear();
	routeSpliceClean_.clear();
	s_routeSpliceRoutes = 0;
	s_routeSpliceWpsSaved = 0;
	buildTravelDestinationsCache();
	{
		// #171: findNearestTown only assigns towns the engine can serve. Name the ones it skips so a
		// new town added to the map without bot data shows up here instead of as stranded bots.
		std::string skipped;
		uint32_t served = 0;
		for (const auto& [id, town] : g_game().map.towns.getTowns()) {
			if (id == 0 || !town) continue;
			if (isServiceableTown(id)) { served++; continue; }
			skipped += fmt::format("{}{} {}", skipped.empty() ? "" : ", ", id, town->getName());
		}
		botlog::debug("[TOWN_DATA] serviceable={} skipped (no bot POIs) = [{}]", served, skipped);
	}
	buildNpcApproachAnchors();
	buildZPortalGraph();
	applyHuntGateCells(); // #328 item 5: after buildLevelGate, so the summary counts door-gated hunts too
	// AFTER buildZPortalGraph on purpose: that builder sweeps the map in this same function, which
	// is the proof the map is loaded and the splice gates can query real tiles here.
	spliceCityRoutesAtLoad();
	buildTravelArriveTargets();
	buildSpellTables();
	buildConjureTables();
	buildSupportSpellTables();
	buildMonsterDamageProfiles(); // #515 hunt-aware protection imbuements
	buildBotHouseIndex();
	rebuildFidgetItemPool();
	loadBotChatPhrases();

	dataPoisoned_ = false;
	dataPoisonReason_.clear();
	lastGoodDataLoadMs_ = OTSYS_TIME();

	size_t pairTotal = 0, poiTotal = 0, travelTotal = 0;
	for (const auto& kv : cityRouteGraphs_) {
		for (const auto& p : kv.second.pairs) { pairTotal += p.second.size(); }
	}
	for (const auto& kv : cityPOIs_) { poiTotal += kv.second.size(); }
	for (const auto& kv : travelPositions_) { travelTotal += kv.second.size(); }
	uint32_t botsOnHunts = 0;
	for (const auto& b : bots_) {
		if (b.huntScriptId != 0) { botsOnHunts++; }
	}
	const int64_t elapsed = botMonoMs() - t0;
	botlog::info("[BOT_DATA_RELOAD] complete scripts={} pois={} routePairs={} travelPos={} "
		"equipment={} advStoneWps={} currentPOI_cleared={} elapsed_ms={}",
		huntScripts_.size(), poiTotal, pairTotal, travelTotal, equipmentData_.size(),
		adventurerStoneRoute_.size(), poiCleared, elapsed);
	return fmt::format("Reloaded authored data in {} ms: scripts={} pois={} routePairs={} "
		"travelPos={} equipment={} currentPOI_cleared={}. Bots currently on hunt scripts: {} "
		"(stale ids re-resolve next tick via the existing abort/reroll branches).",
		elapsed, huntScripts_.size(), poiTotal, pairTotal, travelTotal,
		equipmentData_.size(), poiCleared, botsOnHunts);
}

uint32_t BotEngine::loadMetaCsv() {
	const auto t = BotCsvTable::load(fmt::format("{}/meta.csv", BOT_AUTHORED_DIR),
		{ "key", "value" }, {});
	int64_t formatVersion = -1, nextId = -1;
	for (size_t i = 0; i < t.rowCount(); i++) {
		const std::string key = botCsvLower(botCsvTrim(t.raw(i, "key")));
		if (key == "format_version") {
			if (formatVersion != -1) { t.fail(i, "key", "duplicate key 'format_version'"); }
			formatVersion = t.getInt(i, "value", 1, 1000000);
		} else if (key == "next_script_id") {
			if (nextId != -1) { t.fail(i, "key", "duplicate key 'next_script_id'"); }
			nextId = t.getInt(i, "value", 1, UINT32_MAX);
		} else {
			t.fail(i, "key", fmt::format("unknown meta key '{}'", key));
		}
	}
	if (formatVersion != 1) {
		throw BotCsvError { t.fileName(), 0, 0,
			fmt::format("format_version {} unsupported (expected 1) or missing", formatVersion) };
	}
	if (nextId <= 0) {
		throw BotCsvError { t.fileName(), 0, 0, "missing next_script_id" };
	}
	return static_cast<uint32_t>(nextId);
}

void BotEngine::loadHuntScriptsCsv(std::vector<HuntScript>& out, uint32_t nextScriptId) {
	const std::string dir = BOT_AUTHORED_DIR;
	const auto t = BotCsvTable::load(dir + "/hunt_scripts.csv",
		{ "id", "name", "town_id", "min_level", "max_level", "vocation_mask",
		  "keep_distance_ek", "keep_distance_ms", "keep_distance_ed", "keep_distance_rp",
		  "enabled", "is_quest", "script_category" },
		// Known-passthrough: importer identity + display columns the runtime does not
		// consume. Listed so the unrecognized-column check stays fatal for real typos.
		// BOT_LURE_KITE: min_monsters is OPTIONAL on purpose. The code deploy ships
		// without the column in the CSV at all, so rolling the binary back cannot
		// poison the loader (an unrecognized header column is fatal — bot_csv.cpp).
		// The column arrives later in a data-only commit.
		{ "source", "source_file", "town_name", "script_type", "min_monsters" });

	// Parse ALL scripts (incl. disabled) so a disabled script with a corrupt waypoint
	// file still fails loudly; the enabled filter is applied at the end.
	std::vector<HuntScript> all;
	std::unordered_set<uint32_t> seenIds;
	for (size_t i = 0; i < t.rowCount(); i++) {
		HuntScript s;
		s.id = static_cast<uint32_t>(t.getInt(i, "id", 1, UINT32_MAX));
		if (!seenIds.insert(s.id).second) {
			t.fail(i, "id", fmt::format("duplicate script id {}", s.id));
		}
		if (s.id >= nextScriptId) {
			t.fail(i, "id", fmt::format("id {} >= meta.csv next_script_id {} (ids are never reused; "
				"bump next_script_id via the importer, never by hand-picking an id)", s.id, nextScriptId));
		}
		s.name = t.raw(i, "name");
		if (s.name.empty()) {
			t.fail(i, "name", "empty script name");
		}
		s.townId = static_cast<uint32_t>(t.getInt(i, "town_id", 0, UINT32_MAX));
		s.levelMin = static_cast<uint32_t>(t.getInt(i, "min_level", 0, 100000));
		s.levelMax = static_cast<uint32_t>(t.getInt(i, "max_level", 0, 100000));
		// #32: Dawnport (towns 1 and 2) is for characters of level 8 and below. On Tibia one leaves from
		// level 8 and never returns, so no hunt there may go to a bot above it, whatever the CSV says.
		if ((s.townId == 1 || s.townId == 2) && (s.levelMax == 0 || s.levelMax > DAWNPORT_MAX_LEVEL)) {
			botlog::debug("[PLACE_GUARD] dawnport hunt id={} '{}' max_level {} -> {}", s.id, s.name, s.levelMax, DAWNPORT_MAX_LEVEL);
			s.levelMax = DAWNPORT_MAX_LEVEL;
		}
		// #406: getIntOr: an empty cell means "every vocation", like 0 and 15 (huntVocMaskAllows). Bits 1 MS,
		// 2 ED, 4 RP, 8 EK, 16 MK, 32 strict (no monk via the knight bit); 63 is the widest meaningful mask.
		s.vocationMask = static_cast<uint32_t>(t.getIntOr(i, "vocation_mask", 0, HUNT_VOC_MASK_MAX, 0));
		// getIntOr, not getInt: absent column and empty cell both mean "no lure".
		s.minMonsters = static_cast<uint8_t>(t.getIntOr(i, "min_monsters", 0, 20, 0));
		s.keepDistanceEK = static_cast<uint8_t>(t.getInt(i, "keep_distance_ek", 0, 255));
		s.keepDistanceMS = static_cast<uint8_t>(t.getInt(i, "keep_distance_ms", 0, 255));
		s.keepDistanceED = static_cast<uint8_t>(t.getInt(i, "keep_distance_ed", 0, 255));
		s.keepDistanceRP = static_cast<uint8_t>(t.getInt(i, "keep_distance_rp", 0, 255));
		s.enabled = t.getInt(i, "enabled", 0, 1) != 0;
		s.isQuest = t.getInt(i, "is_quest", 0, 1) != 0;
		s.scriptCategory = t.raw(i, "script_category");
		// Reservation key (spawnGroup) is assigned after waypoints load, from the PHYSICAL
		// patrol area: assignPhysicalSpawnGroups (#29).
		all.push_back(std::move(s));
	}

	// ---- per-script waypoint files: <dir>/hunt_waypoints/<id>.csv, line order = seq ----
	for (auto& script : all) {
		const std::string wpPath = fmt::format("{}/hunt_waypoints/{}.csv", dir, script.id);
		const auto wt = BotCsvTable::load(wpPath, // missing file -> BotCsvError (enabled or not)
			{ "phase", "waypoint_type", "pos_x", "pos_y", "pos_z" },
			// label: viewers read it from the FILE (Milestone 2); deliberately NOT in the
			// ABI Waypoint struct — adding it would force a full rebuild.
			{ "label", "extra_data" });
		int lastRank = 0;
		for (size_t i = 0; i < wt.rowCount(); i++) {
			const std::string phase = botCsvLower(botCsvTrim(wt.raw(i, "phase")));
			int rank = 0;
			if (phase == "travel_to") { rank = 1; }
			else if (phase == "hunt_patrol") { rank = 2; }
			else if (phase == "travel_from") { rank = 3; }
			else { wt.fail(i, "phase", fmt::format("unknown phase '{}'", phase)); }
			if (rank < lastRank) {
				wt.fail(i, "phase", "phase blocks out of canonical order "
					"(travel_to, hunt_patrol, travel_from — any subset, never interleaved)");
			}
			lastRank = rank;

			const Position pos(
				static_cast<uint16_t>(wt.getInt(i, "pos_x", 0, 65535)),
				static_cast<uint16_t>(wt.getInt(i, "pos_y", 0, 65535)),
				static_cast<uint8_t>(wt.getInt(i, "pos_z", 0, 15)));
			// #401: `npc_travel` (an NPC ride) is stored as NPC_INTERACT + "npc_travel:" extra_data, so the ABI
			// enum stays as it is (see botIsNpcTravel). Strict like every other enum: a ride with no NPC, no
			// keyword or no landing, or a ride in the lap, refuses the load.
			const bool npcTravelType = botCsvLower(botCsvTrim(wt.raw(i, "waypoint_type"))) == "npc_travel";
			const WaypointType wpType = npcTravelType ? WaypointType::NPC_INTERACT : botCsvWaypointType(wt, i, "waypoint_type");
			std::string extraData = wt.raw(i, "extra_data");
			if (npcTravelType || (wpType == WaypointType::NPC_INTERACT && extraData.starts_with(NPC_TRAVEL_PREFIX))) {
				NpcTravelSpec spec;
				if (rank == 2) {
					wt.fail(i, "waypoint_type", "npc_travel is a leg row (travel_to / travel_from), never a hunt_patrol row");
				}
				if (!botParseNpcTravel(extraData, spec)) {
					wt.fail(i, "extra_data", fmt::format("npc_travel needs extra_data npc=<name>;say=<keyword>;to=<x>:<y>:<z>, got '{}'", extraData));
				}
				if (!extraData.starts_with(NPC_TRAVEL_PREFIX)) {
					extraData = std::string(NPC_TRAVEL_PREFIX) + extraData;
				}
			}

			Waypoint wp(pos, wpType);
			wp.extraData = extraData;
			// itemId derivation — UNCHANGED from the SQL loader (parity is gated by the
			// Step-5 dump diff): MACHETE default; USE_WITH tries stoi and falls back to 0
			// for non-numeric extra_data (e.g. "tile_item:21104,21105", NPC names).
			if (wpType == WaypointType::MACHETE) {
				wp.itemId = MACHETE_ITEM_ID;
			} else if (wpType == WaypointType::USE_WITH && !extraData.empty()) {
				try { wp.itemId = static_cast<uint16_t>(std::stoi(extraData)); }
				catch (...) { wp.itemId = 0; }
			}
			wp.isWalkOnFc = isWalkOnFcTile(wp.pos);
			if (rank == 1) { script.travelToWaypoints.push_back(wp); }
			else if (rank == 2) { script.patrolWaypoints.push_back(wp); }
			else { script.travelFromWaypoints.push_back(wp); }
		}
	}

	// ---- orphan waypoint files (a file with no matching script id is a stale edit) ----
	for (const auto& entry : std::filesystem::directory_iterator(dir + "/hunt_waypoints")) {
		const std::string fname = entry.path().filename().string();
		if (fname.size() < 5 || fname.substr(fname.size() - 4) != ".csv") {
			continue; // .bak/.tmp generations etc.
		}
		const std::string stem = fname.substr(0, fname.size() - 4);
		uint32_t id = 0;
		try { id = static_cast<uint32_t>(std::stoul(stem)); }
		catch (...) {
			throw BotCsvError { entry.path().string(), 0, 0, "non-numeric waypoint filename" };
		}
		if (!seenIds.count(id)) {
			throw BotCsvError { entry.path().string(), 0, 0,
				fmt::format("orphan waypoint file — no script id {} in hunt_scripts.csv", id) };
		}
	}

	// ---- targets: comma-encoded multi-names split exactly as the SQL loader did ----
	const auto tt = BotCsvTable::load(dir + "/hunt_targets.csv", { "script_id", "monster_name" }, {});
	std::unordered_map<uint32_t, HuntScript*> byId;
	for (auto& s : all) {
		byId[s.id] = &s;
	}
	for (size_t i = 0; i < tt.rowCount(); i++) {
		const uint32_t sid = static_cast<uint32_t>(tt.getInt(i, "script_id", 1, UINT32_MAX));
		const auto it = byId.find(sid);
		if (it == byId.end()) {
			tt.fail(i, "script_id", fmt::format("no script id {} in hunt_scripts.csv", sid));
		}
		const std::string names = tt.raw(i, "monster_name");
		std::istringstream ss(names);
		std::string name;
		while (std::getline(ss, name, ',')) {
			const auto start = name.find_first_not_of(" \t");
			const auto end = name.find_last_not_of(" \t");
			if (start != std::string::npos) {
				name = name.substr(start, end - start + 1);
				std::transform(name.begin(), name.end(), name.begin(), ::tolower);
				it->second->targetNames.push_back(name);
			}
		}
	}

	// ---- enabled filter LAST (so disabled scripts' files were still validated) ----
	out.clear();
	for (auto& s : all) {
		if (s.enabled) {
			out.push_back(std::move(s));
		}
	}
	assignPhysicalSpawnGroups(out);
	if (!csvQuiet_) {
		botlog::info("[BotEngine] Loaded {} hunt scripts with waypoints and targets", out.size());
	}
}

// #29 one bot per PHYSICAL spawn. The reservation key used to be the lowercased script
// name, so "Meriana Gargoyle Cave" and "... Lure", or the three Mutated Humans scripts,
// each got their own bot on the same tiles. Here every non-quest hunt script's patrol
// waypoints are bucketed into 8x8 cells per floor; two scripts are merged (union-find)
// when they share >= SPAWN_GROUP_MIN_CELLS cells AND that is >= SPAWN_GROUP_MIN_FRAC of
// the smaller script's cells. The fraction stops chaining: a long surface patrol that
// clips one corner of a cave entrance does not pull a whole city into one group
// (measured offline on the 223 enabled hunts: no fraction = one 84-script group;
// 0.5 = 186 groups, largest 11 = the Edron Vampire Crypt / Old Fortress complex).
// Quests and "traveling" scripts hold no reservation, so they keep their name key.
// Singletons keep the old name key; merged groups get "geo:<lowest member id>".
void BotEngine::assignPhysicalSpawnGroups(std::vector<HuntScript>& scripts) {
	constexpr size_t SPAWN_GROUP_MIN_CELLS = 3;
	constexpr double SPAWN_GROUP_MIN_FRAC = 0.5;
	const size_t n = scripts.size();
	std::vector<std::unordered_set<uint64_t>> cells(n);
	std::vector<bool> eligible(n, false);
	for (size_t i = 0; i < n; i++) {
		auto& s = scripts[i];
		s.spawnGroup = s.name;
		std::transform(s.spawnGroup.begin(), s.spawnGroup.end(), s.spawnGroup.begin(), ::tolower);
		if (s.isQuest || s.scriptCategory != "hunt") {
			continue;
		}
		for (const auto& wp : s.patrolWaypoints) {
			cells[i].insert((static_cast<uint64_t>(wp.pos.x / 8) << 24) | (static_cast<uint64_t>(wp.pos.y / 8) << 8) | wp.pos.z);
		}
		eligible[i] = !cells[i].empty();
	}
	std::vector<size_t> parent(n);
	for (size_t i = 0; i < n; i++) {
		parent[i] = i;
	}
	auto find = [&](size_t x) {
		while (parent[x] != x) {
			parent[x] = parent[parent[x]];
			x = parent[x];
		}
		return x;
	};
	for (size_t a = 0; a < n; a++) {
		if (!eligible[a]) {
			continue;
		}
		for (size_t b = a + 1; b < n; b++) {
			if (!eligible[b]) {
				continue;
			}
			const bool aSmall = cells[a].size() <= cells[b].size();
			const auto& small = aSmall ? cells[a] : cells[b];
			const auto& big = aSmall ? cells[b] : cells[a];
			size_t shared = 0;
			for (const uint64_t c : small) {
				shared += big.count(c);
			}
			if (shared >= SPAWN_GROUP_MIN_CELLS && static_cast<double>(shared) >= SPAWN_GROUP_MIN_FRAC * static_cast<double>(small.size())) {
				parent[find(a)] = find(b);
			}
		}
	}
	std::unordered_map<size_t, std::vector<size_t>> groups;
	for (size_t i = 0; i < n; i++) {
		if (eligible[i]) {
			groups[find(i)].push_back(i);
		}
	}
	std::vector<const std::vector<size_t>*> merged;
	for (const auto& [root, members] : groups) {
		if (members.size() < 2) {
			continue;
		}
		uint32_t minId = UINT32_MAX;
		for (const size_t m : members) {
			minId = std::min(minId, scripts[m].id);
		}
		for (const size_t m : members) {
			scripts[m].spawnGroup = fmt::format("geo:{}", minId);
		}
		merged.push_back(&members);
	}
	if (csvQuiet_) {
		return;
	}
	std::sort(merged.begin(), merged.end(), [](const auto* x, const auto* y) { return x->size() > y->size(); });
	size_t eligibleCount = 0;
	for (const bool e : eligible) {
		eligibleCount += e ? 1 : 0;
	}
	std::string top;
	for (size_t g = 0; g < merged.size() && g < 5; g++) {
		top += fmt::format(" [{}:{}", scripts[(*merged[g])[0]].spawnGroup, merged[g]->size());
		for (size_t k = 0; k < merged[g]->size() && k < 4; k++) {
			top += fmt::format(" '{}'", scripts[(*merged[g])[k]].name);
		}
		top += merged[g]->size() > 4 ? " ...]" : "]";
	}
	botlog::debug("[SPAWN_GROUPS] scripts={} groups={} merged={} largest:{}", eligibleCount, groups.size(), merged.size(), top);
}

void BotEngine::loadCityPOIsCsv(std::unordered_map<uint32_t, std::vector<BotPOI>>& out) {
	const auto t = BotCsvTable::load(fmt::format("{}/city_pois.csv", BOT_AUTHORED_DIR),
		{ "town_id", "name", "pos_x", "pos_y", "pos_z", "poi_type", "enabled" },
		// weight: SELECTed-but-never-assigned in the SQL loader — the no-read is kept
		// AS-IS (do not start honoring it during a migration; separate decision).
		{ "weight" });
	out.clear();
	std::set<std::pair<uint32_t, std::string>> seen;
	uint32_t count = 0;
	for (size_t i = 0; i < t.rowCount(); i++) {
		if (t.getInt(i, "enabled", 0, 1) == 0) {
			continue; // parity with WHERE enabled = 1
		}
		const uint32_t townId = static_cast<uint32_t>(t.getInt(i, "town_id", 0, UINT32_MAX));
		BotPOI poi;
		poi.name = t.raw(i, "name");
		if (poi.name.empty()) {
			t.fail(i, "name", "empty POI name");
		}
		if (!seen.insert({ townId, poi.name }).second) {
			t.fail(i, "name", fmt::format("duplicate POI ({}, '{}')", townId, poi.name));
		}
		poi.pos = Position(
			static_cast<uint16_t>(t.getInt(i, "pos_x", 0, 65535)),
			static_cast<uint16_t>(t.getInt(i, "pos_y", 0, 65535)),
			static_cast<uint8_t>(t.getInt(i, "pos_z", 0, 15)));
		const std::string typeStr = botCsvLower(botCsvTrim(t.raw(i, "poi_type")));
		if (typeStr == "depot") { poi.type = POIType::DEPOT; }
		else if (typeStr == "depot_outside") { poi.type = POIType::DEPOT_OUTSIDE; }
		else if (typeStr == "temple") { poi.type = POIType::TEMPLE; }
		else if (typeStr == "boat") { poi.type = POIType::BOAT; }
		else if (typeStr == "shop") { poi.type = POIType::SHOP; }
		else if (typeStr == "npc") { poi.type = POIType::NPC; }
		else if (typeStr == "adventurer_stone") { poi.type = POIType::ADVENTURER_STONE; }
		else {
			// The SQL loader's silent else -> DEPOT fallback dies here, same stroke as
			// parseWaypointType's NODE fallback.
			t.fail(i, "poi_type", fmt::format("unknown poi_type '{}'", typeStr));
		}
		out[townId].push_back(std::move(poi));
		count++;
	}
	if (!csvQuiet_) {
		botlog::debug("[BotEngine] Loaded {} POIs for {} towns", count, out.size());
	}
}

void BotEngine::loadCityRoutesCsv(std::unordered_map<uint32_t, CityRouteGraph>& outGraphs,
                                  std::vector<Waypoint>& outAdvStone) {
	const std::string dir = BOT_AUTHORED_DIR;
	const auto rt = BotCsvTable::load(dir + "/city_routes.csv",
		{ "town_id", "source_name", "enabled" }, {});

	struct RouteDef {
		uint32_t townId = 0;
		std::string sourceName;
		bool enabled = true;
		size_t defLine = 0;               // for error messages
		std::vector<Waypoint> wps;        // filled from the town file
		bool hasWps = false;
	};
	std::vector<RouteDef> defs;                       // file order == legacy DB id order
	std::map<uint32_t, std::vector<size_t>> byTown;   // townId -> defs indices, in file order
	std::set<std::pair<uint32_t, std::string>> identity;
	for (size_t i = 0; i < rt.rowCount(); i++) {
		RouteDef d;
		d.townId = static_cast<uint32_t>(rt.getInt(i, "town_id", 0, UINT32_MAX));
		d.sourceName = rt.raw(i, "source_name");
		if (d.sourceName.empty()) {
			rt.fail(i, "source_name", "empty source_name");
		}
		if (!identity.insert({ d.townId, d.sourceName }).second) {
			rt.fail(i, "source_name", fmt::format("duplicate route ({}, '{}')", d.townId, d.sourceName));
		}
		d.enabled = rt.getInt(i, "enabled", 0, 1) != 0;
		d.defLine = rt.sourceLine(i);
		byTown[d.townId].push_back(defs.size());
		defs.push_back(std::move(d));
	}

	// ---- per-town waypoint files: exactly one town_<id>.csv per distinct town_id ----
	for (const auto& [townId, defIdxs] : byTown) {
		const std::string path = fmt::format("{}/city_route_waypoints/town_{}.csv", dir, townId);
		const auto wt = BotCsvTable::load(path, // missing file for a listed town -> error
			{ "source_name", "waypoint_type", "pos_x", "pos_y", "pos_z" },
			{ "action_label" });
		// group rows by consecutive source_name; a name reappearing after a different
		// one means the file was hand-scrambled -> hard error
		std::unordered_map<std::string, size_t> defBySource;
		for (const size_t di : defIdxs) {
			defBySource[defs[di].sourceName] = di;
		}
		std::unordered_set<std::string> closedGroups;
		std::string current;
		RouteDef* def = nullptr;
		for (size_t i = 0; i < wt.rowCount(); i++) {
			const std::string sname = wt.raw(i, "source_name");
			if (sname != current) {
				if (!closedGroups.insert(sname).second) {
					wt.fail(i, "source_name", fmt::format(
						"non-consecutive waypoint group '{}' (its rows must be contiguous)", sname));
				}
				const auto it = defBySource.find(sname);
				if (it == defBySource.end()) {
					wt.fail(i, "source_name", fmt::format(
						"orphan waypoint group '{}' — no matching city_routes.csv row for town {}",
						sname, townId));
				}
				current = sname;
				def = &defs[it->second];
				def->hasWps = true;
			}
			const Position pos(
				static_cast<uint16_t>(wt.getInt(i, "pos_x", 0, 65535)),
				static_cast<uint16_t>(wt.getInt(i, "pos_y", 0, 65535)),
				static_cast<uint8_t>(wt.getInt(i, "pos_z", 0, 15)));
			const WaypointType wpType = botCsvWaypointType(wt, i, "waypoint_type");
			const std::string actionLabel = wt.raw(i, "action_label");
			uint16_t itemId = 0;
			// UNCHANGED from the SQL loader: USE_WITH tries stoi on action_label, 0 on failure.
			if (wpType == WaypointType::USE_WITH && !actionLabel.empty()) {
				try { itemId = static_cast<uint16_t>(std::stoi(actionLabel)); }
				catch (...) { itemId = 0; }
			}
			auto& newWp = def->wps.emplace_back(pos, wpType, itemId, actionLabel);
			newWp.isWalkOnFc = isWalkOnFcTile(pos);
		}
	}

	// ---- orphan town files (a file for a town with no routes is a stale edit) ----
	for (const auto& entry : std::filesystem::directory_iterator(dir + "/city_route_waypoints")) {
		const std::string fname = entry.path().filename().string();
		if (fname.size() < 5 || fname.substr(fname.size() - 4) != ".csv") {
			continue; // .bak/.tmp generations
		}
		uint32_t townId = 0;
		if (fname.rfind("town_", 0) != 0) {
			throw BotCsvError { entry.path().string(), 0, 0, "route-waypoint filename must be town_<id>.csv" };
		}
		try { townId = static_cast<uint32_t>(std::stoul(fname.substr(5, fname.size() - 9))); }
		catch (...) {
			throw BotCsvError { entry.path().string(), 0, 0, "non-numeric town id in filename" };
		}
		if (!byTown.count(townId)) {
			throw BotCsvError { entry.path().string(), 0, 0,
				fmt::format("orphan town file — no city_routes.csv row has town_id {}", townId) };
		}
	}

	// ---- build graphs: two-pass POI extraction, semantics identical to the SQL loader
	// (source-side first-wins, then destination-side fill). PARITY: a route row with NO
	// waypoint group loads as nothing — today's INNER JOIN made ~20 such rows invisible
	// and the CSV loader must not "fix" that (guide §3.4). ----
	outGraphs.clear();
	outAdvStone.clear();
	struct ParsedRoute { uint32_t townId; std::string dst; std::vector<Waypoint>* wps; };
	std::vector<ParsedRoute> parsedRoutes;
	uint32_t totalPairs = 0;
	uint32_t skippedUnparsed = 0;  // source_name with no 'town|src~dst:' shape
	// Contested POI names whose routes disagree about the position by enough to matter.
	struct PoiConflict {
		uint32_t townId;
		std::string name;
		Position kept;
		Position other;
		uint32_t spread;
	};
	std::vector<PoiConflict> poiConflicts;
	for (auto& def : defs) {
		if (!def.enabled || !def.hasWps) {
			continue;
		}
		// town_id=0 sentinel = global/shared route. Only the Adventurer's Stone tour is
		// legal there.
		if (def.townId == 0) {
			if (def.sourceName.find("adventurer_stone") != std::string::npos) {
				outAdvStone = def.wps;
				if (!csvQuiet_) {
					botlog::debug("[BotEngine] Loaded global adventurer_stone route ({} waypoints)",
						outAdvStone.size());
				}
			} else {
				// STRICTNESS UPGRADE #1 (guide §2.5): the SQL loader WARNed and skipped an
				// unknown global route; that silence hid data errors. Zero live rows trip this.
				throw BotCsvError { fmt::format("{}/city_routes.csv", dir), def.defLine, 0,
					fmt::format("unknown global (town_id=0) route source_name '{}' — only "
						"adventurer_stone routes may be global", def.sourceName) };
			}
			continue;
		}
		// Parse "townname|source~destination:" -> src, dst (lowercased)
		const auto pipePos = def.sourceName.find('|');
		std::string afterPipe = pipePos == std::string::npos ? "" : def.sourceName.substr(pipePos + 1);
		if (!afterPipe.empty() && afterPipe.back() == ':') {
			afterPipe.pop_back();
		}
		const auto tildePos = afterPipe.find('~');
		if (pipePos == std::string::npos || tildePos == std::string::npos) {
			// PARITY, not a strictness upgrade. The plan asserted "zero live rows trip
			// this" — that was WRONG: 20 enabled routes (the depot|<town>|<n>: forms)
			// have no '~', which is exactly why 1831 route rows yield the 1810 pairs the
			// journal reports. The SQL loader `continue`s past them, so we skip too.
			// Throwing here would abort the whole load on good production data, and
			// "clean up the dead rows" is a behavior change that does not belong inside
			// a migration whose gate is a byte-identical dump.
			skippedUnparsed++;
			if (skippedUnparsed <= 3 && !csvQuiet_) {
				botlog::debug("[BOT_CSV] city_routes.csv:{}: source_name '{}' is not "
					"'town|src~dst:' — route skipped (pre-existing; matches the SQL loader)",
					def.defLine, def.sourceName);
			}
			continue;
		}
		std::string src = botCsvLower(afterPipe.substr(0, tildePos));
		std::string dst = botCsvLower(afterPipe.substr(tildePos + 1));

		auto& graph = outGraphs[def.townId];
		graph.pairs[src][dst] = def.wps;
		totalPairs++;

		// Pass 1: POI position from the SOURCE side (first NODE/STAND waypoint, else
		// front()). File order decides, and file order is legacy id order.
		//
		// FIRST-WINS IS DELIBERATELY KEPT. The migration plan called for flipping this
		// to overwrite ("a changed POI position is silently never picked up"), but that
		// bug was about cityRouteGraphs_ never being cleared across reloads, and the
		// fresh-engine design already fixed it — every load rebuilds from scratch.
		//
		// What remains is that 143 (town, src) names are claimed by more than one route,
		// and the routes DISAGREE about where the POI is. Measured on live data: 27 agree
		// exactly, 25 are within 3 tiles, 67 within 10 — but 24 are further apart, the
		// worst being 'meriana.exit' in Liberty Bay at 148 tiles. Flipping to last-wins
		// would silently relocate ~116 POIs on no principle better than "the other one",
		// so it is not a fix. The actual defect is that the disagreement is invisible.
		// So: keep the deterministic winner, and REPORT the conflicts (below).
		if (!def.wps.empty()) {
			Position poiPos = def.wps.front().pos;
			for (const auto& wp : def.wps) {
				if (wp.type == WaypointType::NODE || wp.type == WaypointType::STAND) {
					poiPos = wp.pos;
					break;
				}
			}
			const auto existing = graph.pois.find(src);
			if (existing == graph.pois.end()) {
				graph.pois[src] = poiPos;
			} else {
				// Contested name. Only report a MEANINGFUL disagreement — a couple of
				// tiles is normal drift between two hand-recorded routes and would
				// drown the real cases in noise.
				const Position& kept = existing->second;
				const uint32_t spread = std::max(
					static_cast<uint32_t>(std::abs(static_cast<int>(kept.x) - static_cast<int>(poiPos.x))),
					static_cast<uint32_t>(std::abs(static_cast<int>(kept.y) - static_cast<int>(poiPos.y))));
				if (spread > 10 || kept.z != poiPos.z) {
					// One NAME can be contested by many routes (meriana.exit has six), so
					// collapse to the worst disagreement per (town, name) — otherwise the
					// count is per-route and the "worst offenders" list prints the same
					// POI five times, which is what the first version of this did.
					auto existingConflict = std::find_if(poiConflicts.begin(), poiConflicts.end(),
						[&](const PoiConflict& c) { return c.townId == def.townId && c.name == src; });
					if (existingConflict == poiConflicts.end()) {
						poiConflicts.push_back({ def.townId, src, kept, poiPos, spread });
					} else if (spread > existingConflict->spread) {
						existingConflict->other = poiPos;
						existingConflict->spread = spread;
					}
				}
			}
		}
		parsedRoutes.push_back({ def.townId, dst, &def.wps });
	}
	// Pass 2: fill MISSING POI positions from the DESTINATION side (last waypoint).
	for (const auto& pr : parsedRoutes) {
		if (pr.wps->empty()) {
			continue;
		}
		auto& graph = outGraphs[pr.townId];
		if (graph.pois.find(pr.dst) == graph.pois.end()) {
			graph.pois[pr.dst] = pr.wps->back().pos;
		}
	}
	if (!poiConflicts.empty() && !csvQuiet_) {
		std::sort(poiConflicts.begin(), poiConflicts.end(),
			[](const PoiConflict& a, const PoiConflict& b) { return a.spread > b.spread; });
		botlog::debug("[BOT_CSV] {} contested route POI name(s) disagree about position by >10 "
			"tiles or across floors. The FIRST route in file order wins; the others are "
			"ignored. Worst offenders:", poiConflicts.size());
		for (size_t i = 0; i < poiConflicts.size() && i < 5; i++) {
			const auto& c = poiConflicts[i];
			botlog::debug("[BOT_CSV]   town {} '{}' kept ({},{},{}) ignored ({},{},{}) spread={}",
				c.townId, c.name, c.kept.x, c.kept.y, c.kept.z,
				c.other.x, c.other.y, c.other.z, c.spread);
		}
	}
	if (skippedUnparsed > 0 && !csvQuiet_) {
		botlog::debug("[BOT_CSV] {} city route(s) skipped for an unparseable source_name "
			"(pre-existing; this is why {} rows yield {} pairs)",
			skippedUnparsed, totalPairs + skippedUnparsed, totalPairs);
	}
	if (!csvQuiet_) {
		botlog::debug("[BotEngine] Loaded {} city route pairs across {} towns",
			totalPairs, outGraphs.size());
	}
}

void BotEngine::loadTravelPositionsCsv(
	std::unordered_map<uint32_t, std::vector<std::pair<Position, std::string>>>& outPositions,
	std::unordered_map<uint32_t, std::string>& outNames) {
	const std::string dir = BOT_AUTHORED_DIR;

	// town_mapping.csv first — the join target
	const auto mt = BotCsvTable::load(dir + "/town_mapping.csv",
		{ "source_name", "canary_town_id" }, {});
	std::unordered_map<std::string, uint32_t> mapping; // exact source_name -> town id
	for (size_t i = 0; i < mt.rowCount(); i++) {
		const std::string sname = mt.raw(i, "source_name");
		if (sname.empty()) {
			mt.fail(i, "source_name", "empty source_name");
		}
		if (!mapping.emplace(sname, static_cast<uint32_t>(mt.getInt(i, "canary_town_id", 1, UINT32_MAX))).second) {
			mt.fail(i, "source_name", fmt::format("duplicate mapping for '{}'", sname));
		}
	}

	const auto t = BotCsvTable::load(dir + "/travel_positions.csv",
		{ "source_name", "pos_x", "pos_y", "pos_z" }, {});
	outPositions.clear();
	outNames.clear();
	for (size_t i = 0; i < t.rowCount(); i++) {
		const std::string sourceName = t.raw(i, "source_name");
		const auto mapIt = mapping.find(sourceName);
		if (mapIt == mapping.end()) {
			// DELIBERATE LENIENT EXCEPTION (guide §2.5): the SQL loader's INNER JOIN
			// silently dropped unmapped rows (26 exist, 25 load). WARN-and-skip preserves
			// that semantics without blocking cold boot on legacy data cleanup. Exactly
			// ONE such line is expected in the journal until Milestone 2 cleans the row.
			if (!csvQuiet_) {
				botlog::warn("[BOT_CSV] travel position '{}' has no town mapping — skipped", sourceName);
			}
			continue;
		}
		const uint32_t townId = mapIt->second;
		const Position pos(
			static_cast<uint16_t>(t.getInt(i, "pos_x", 0, 65535)),
			static_cast<uint16_t>(t.getInt(i, "pos_y", 0, 65535)),
			static_cast<uint8_t>(t.getInt(i, "pos_z", 0, 15)));

		// Route-POI derivation and canonical-row handling — UNCHANGED from the SQL loader.
		std::string routePOI = "boat";
		const std::string lowerSource = botCsvLower(sourceName);
		if (lowerSource.find("carpet") != std::string::npos) {
			routePOI = "carpet";
		}
		auto& positions = outPositions[townId];
		const auto town = g_game().map.towns.getTown(townId);
		const std::string townName = town ? town->getName() : "";
		// #282: "<Town> Shrine" is the stand by the town's elemental-shrine portal (Feyrist: by its exit
		// shrine), where `*~shrine:` routes end. Not a dock: getTravelPosition/nearestTravelDock skip it,
		// startTravel crosses through it (shrineStand). It never names the town (travelTownNames_ is the
		// bot's townName).
		if (lowerSource.find("shrine") != std::string::npos) {
			positions.push_back({ pos, "shrine" });
			if (!townName.empty()) {
				outNames.emplace(townId, townName);
			}
			botlog::debug("[BotEngine] Shrine travel position for town {} = '{}' ({},{},{})",
				townId, sourceName, pos.x, pos.y, pos.z);
			continue;
		}
		// #291: "<Town> Carpet Exit" is the stand beside a ONE-WAY carpet (Roshamuul's, to the Thais
		// temple), where `*~carpet:` routes end. Nothing lands there, so it is no dock either: skipped by
		// getTravelPosition/nearestTravelDock, used by startTravel through exitStand.
		if (lowerSource.find("carpet exit") != std::string::npos) {
			positions.push_back({ pos, "carpet_exit" });
			if (!townName.empty()) {
				outNames.emplace(townId, townName);
			}
			botlog::debug("[BotEngine] Carpet exit travel position for town {} = '{}' ({},{},{})",
				townId, sourceName, pos.x, pos.y, pos.z);
			continue;
		}
		const bool isCanonical = !townName.empty() && strcasecmp(sourceName.c_str(), townName.c_str()) == 0;
		if (isCanonical) {
			positions.insert(positions.begin(), { pos, routePOI });
			outNames[townId] = sourceName;
			botlog::debug("[BotEngine] Travel position for town {} = '{}' ({},{},{}) poi={}",
				townId, sourceName, pos.x, pos.y, pos.z, routePOI);
		} else {
			positions.push_back({ pos, routePOI });
			if (outNames.find(townId) == outNames.end()) {
				outNames[townId] = sourceName;
			}
			botlog::debug("[BotEngine] Travel position (alt) for town {} = '{}' ({},{},{}) poi={}",
				townId, sourceName, pos.x, pos.y, pos.z, routePOI);
		}
	}
	uint32_t total = 0;
	for (const auto& [id, positions] : outPositions) {
		total += positions.size();
	}
	if (!csvQuiet_) {
		botlog::debug("[BotEngine] Loaded {} travel positions for {} towns", total, outPositions.size());
	}
}

void BotEngine::loadEquipmentCsv(std::unordered_map<uint32_t, BotEquipment>& out) {
	const auto t = BotCsvTable::load(fmt::format("{}/equipment.csv", BOT_AUTHORED_DIR),
		{ "level", "vocation", "slot_head", "slot_armor", "slot_legs", "slot_feet",
		  "slot_right", "slot_left", "slot_backpack" }, {});
	out.clear();
	for (size_t i = 0; i < t.rowCount(); i++) {
		const uint32_t level = static_cast<uint32_t>(t.getInt(i, "level", 1, 100000));
		const uint32_t voc = static_cast<uint32_t>(t.getInt(i, "vocation", 0, 9));
		// Slots are OPTIONAL and default to 0. Parity: the SQL loader read these with
		// getNumber<uint16_t>(), which yields 0 for NULL, and 463 live rows have a NULL
		// slot_left (two-handed weapons carry no shield). Requiring a value here would
		// reject good production data — found by the offline validator, not by review.
		BotEquipment eq;
		eq.head = static_cast<uint16_t>(t.getIntOr(i, "slot_head", 0, 65535, 0));
		eq.armor = static_cast<uint16_t>(t.getIntOr(i, "slot_armor", 0, 65535, 0));
		eq.legs = static_cast<uint16_t>(t.getIntOr(i, "slot_legs", 0, 65535, 0));
		eq.feet = static_cast<uint16_t>(t.getIntOr(i, "slot_feet", 0, 65535, 0));
		eq.weapon = static_cast<uint16_t>(t.getIntOr(i, "slot_right", 0, 65535, 0)); // right = weapon hand
		eq.shield = static_cast<uint16_t>(t.getIntOr(i, "slot_left", 0, 65535, 0));  // left  = shield hand
		eq.backpack = static_cast<uint16_t>(t.getIntOr(i, "slot_backpack", 0, 65535, 0));
		if (!out.emplace(level * 10 + voc, eq).second) {
			t.fail(i, "level", fmt::format("duplicate equipment key (level {}, vocation {})", level, voc));
		}
	}
	if (!csvQuiet_) {
		botlog::debug("[BotEngine] Loaded {} equipment loadouts", out.size());
	}

	// One-shot forge-tier map sanity dump — VERBATIM MOVE of the block previously at the
	// tail of loadEquipmentData (bot_data.cpp:744-751). Content unchanged.
	botlog::debug("[BotEngine] Forge-tier map: "
		"lv100={} lv249={} lv250={} lv375={} lv500={} lv600={} lv700={} lv800={} lv900={} lv1050={} lv1200={} lv1800={}",
		botForgeTierForLevel(100), botForgeTierForLevel(249), botForgeTierForLevel(250),
		botForgeTierForLevel(375), botForgeTierForLevel(500), botForgeTierForLevel(600),
		botForgeTierForLevel(700), botForgeTierForLevel(800), botForgeTierForLevel(900),
		botForgeTierForLevel(1050), botForgeTierForLevel(1200), botForgeTierForLevel(1800));
}

// Everything derived from the world / live registries / config that must be rebuilt after
// authored data is (re)loaded. This is the tail of the pre-CSV loadHuntData, moved intact.
// Nothing here holds a raw pointer into the authored containers, and buildZPortalGraph is a
// cache hit whenever the map file is unchanged.
void BotEngine::rebuildDerivedTables() {
	// Reload drops every in-flight ice-fishing session; the waypoint data behind them was
	// just replaced.
	iceFishing_.clear();

	// BOT_NAV_REALISM Phase 8: derive NPC approach tiles from the live world. Must run AFTER
	// the POI/route swap (it reuses the town gate + temple positions).
	buildNpcApproachAnchors();

	// TRUE MULTI-FLOOR: whole-map portal graph for the cross-z route planner. Sector-cache
	// sweep, idempotent; emits [ZGRAPH] portals=N ... built in T ms.
	buildZPortalGraph();
	applyHuntGateCells(); // #328 item 5 (idempotent: max-merge, levelMin only rises)

	// Build dynamic spell tables from server registry + Lua file parsing
	buildSpellTables();

	// BOT_SUPPLY_REALISM: rune/ammo conjure spells, parsed from the shipped Lua the same way
	// the attack-rune tables are. Must run AFTER the spell registry is available.
	buildConjureTables();

	// Ambient support spells (haste/light/shield/heals/cures). Same ordering requirement as
	// buildConjureTables, and it additionally cross-references getHealSpells().
	buildSupportSpellTables();
	buildMonsterDamageProfiles(); // #515 hunt-aware protection imbuements

	// BOT_HOUSE_VISIT: which houses belong to bots, by town. Rebuilt every load to pick up
	// ownership changes.
	buildBotHouseIndex();

	rebuildFidgetItemPool();

	// BOT_LIVENESS_PACK Phase C.2 + D: load chat phrase corpus.
	loadBotChatPhrases();
}

void BotEngine::rebuildFidgetItemPool() {
	// BOT_LIVENESS_PACK: build the fidget-drop item pool from NPC shops that trade in GOLD.
	//
	// ItemType.buyPrice is currency-BLIND: npcs.cpp loadShop stores the raw shop number
	// regardless of the NPC's currency (npcs.hpp:39 currencyId, default ITEM_GOLD_COIN=3031).
	// So token traders (e.g. Yana sells "of destruction" weapons for 50 GOLD TOKENS) would
	// otherwise inject expensive items into the "<1000 gp" pool. We therefore walk the NPC
	// registry directly and only accept items sold by a GOLD-currency NPC for
	// 0 < buyPrice < threshold that are normal carryable items (pickupable + movable;
	// containers + stackables allowed). General, not a hardcoded list — any non-gold
	// currency (silver/gold token, future platinum/crystal shops) is auto-excluded.
	// The shop walk is iterative + depth-capped against malformed datapack childShop nesting.
	// NpcTypes register at g_npcs().load() (before Game::start) and persist across reload.
	
	//
	// #168 (15.25): upstream added the "Test Server" NPC (data-otservbr-global/npc/test_server.lua),
	// a gold-currency shop built from items.xml that sells EVERY piece of equipment for 1 gp. It is
	// not placed on the map, but its NpcType is registered, so medusa shields, cobra hoods and
	// dwarven legs all passed "0 < buyPrice < max" and the pool tripled (1552 vs ~526 on 15.00).
	// Two guards: skip that NPC by name (upstream's own price checker special-cases the same
	// name), and refuse any item some NPC BUYS from players for >= the threshold
	// (ItemType::sellPrice is the highest NPC buy-back price) -- an item worth that much to an NPC
	// is not litter whatever a shop lists it for.
	const uint32_t maxValue = static_cast<uint32_t>(g_configManager().getNumber(BOT_FIDGET_MAX_ITEM_VALUE_GP));
	safeFidgetItemIds_.clear();
	std::unordered_map<uint16_t, uint32_t> poolPrice;  // itemId -> highest accepted gold shop price
	uint32_t skippedTestServer = 0, skippedResale = 0;
	for (const auto& [npcName, npcType] : g_npcs().getNpcTypes()) {
		if (!npcType || npcType->getCurrencyId() != ITEM_GOLD_COIN) {
			continue;  // skip token / non-gold traders — their prices aren't in gp
		}
		if (strcasecmp(npcType->name.c_str(), "Test Server") == 0 || strcasecmp(npcName.c_str(), "test server") == 0) {
			++skippedTestServer;
			continue;
		}
		// Iterative walk of the shop tree (top-level blocks + nested childShop menus).
		std::vector<std::pair<const std::vector<ShopBlock>*, int>> stack;
		stack.emplace_back(&npcType->getShopItems(), 0);
		while (!stack.empty()) {
			const auto* blocks = stack.back().first;
			const int depth = stack.back().second;
			stack.pop_back();
			if (depth > 8) {
				continue;  // pathological nesting guard
			}
			for (const auto& sb : *blocks) {
				if (sb.itemBuyPrice > 0 && sb.itemBuyPrice < maxValue) {
					const ItemType& it = Item::items.getItemType(sb.itemId);
					if (it.id != 0 && it.pickupable && it.movable) {
						if (it.sellPrice >= maxValue) {
							++skippedResale;
						} else {
							auto [pit, fresh] = poolPrice.try_emplace(sb.itemId, sb.itemBuyPrice);
							if (fresh) {
								safeFidgetItemIds_.push_back(sb.itemId);
							} else if (sb.itemBuyPrice > pit->second) {
								pit->second = sb.itemBuyPrice;
							}
						}
					}
				}
				if (!sb.childShop.empty()) {
					stack.emplace_back(&sb.childShop, depth + 1);
				}
			}
		}
	}

	// Boot visibility (#168): pool size, the highest price in it and its 5 dearest items, so a
	// datapack change that lets equipment in shows up in the journal instead of on the floor.
	std::vector<std::pair<uint32_t, uint16_t>> byPrice;
	byPrice.reserve(poolPrice.size());
	uint32_t poolMax = 0;
	for (const auto& [id, price] : poolPrice) {
		byPrice.emplace_back(price, id);
		poolMax = std::max(poolMax, price);
	}
	const size_t topN = std::min<size_t>(5, byPrice.size());
	std::partial_sort(byPrice.begin(), byPrice.begin() + topN, byPrice.end(),
		[](const auto& l, const auto& r) { return l.first != r.first ? l.first > r.first : l.second < r.second; });
	std::string top;
	for (size_t i = 0; i < topN; ++i) {
		const ItemType& it = Item::items.getItemType(byPrice[i].second);
		top += fmt::format("{}{} ({}) {}gp", i ? ", " : "", it.name, byPrice[i].second, byPrice[i].first);
	}
	botlog::debug("[BotEngine] Loaded {} gold-NPC-buyable fidget item IDs (max buy price {} gp)",
		safeFidgetItemIds_.size(), maxValue);
	botlog::debug("[FIDGET_POOL] size={} poolMaxGp={} limitGp={} skippedTestServerNpc={} skippedResale>=limit={} top5=[{}]",
		safeFidgetItemIds_.size(), poolMax, maxValue, skippedTestServer, skippedResale, top);
}

void BotEngine::buildTravelDestinationsCache() {
	// Build all-to-all travel destination cache. Sources = all towns with travel_positions.
	// Destinations = same set, FILTERED to towns that have ANY route ending at "depot"
	// OR "temple" (matches the live arrival fallback chain in doTraveling phase 3 at
	// line ~16498-16501, which tries arrivalPOI→depot, arrivalPOI→temple, ""→depot,
	// ""→temple — the empty "" triggers findBestRouteSource auto-detection of any
	// source POI). So Farmine with only carpet→temple, or a town with only
	// shop→depot, both qualify.
	// Runs AFTER the commit in reloadBotData(), so cityRouteGraphs_ and travelPositions_
	// are both the freshly-swapped-in containers. (Pre-CSV this relied on loadCityRoutes
	// calling loadTravelPositions from its tail; the swap now commits both together.)
	auto townHasArrivalRoute = [this](uint32_t townId) -> bool {
		auto it = cityRouteGraphs_.find(townId);
		if (it == cityRouteGraphs_.end()) return false;
		for (const auto& srcAndDsts : it->second.pairs) {
			const auto& dstMap = srcAndDsts.second;
			if (dstMap.count("depot") || dstMap.count("temple")) return true;
		}
		return false;
	};
	std::vector<uint32_t> allSources;
	std::vector<uint32_t> validDests;
	allSources.reserve(travelPositions_.size());
	validDests.reserve(travelPositions_.size());
	for (const auto& tp : travelPositions_) {
		uint32_t id = tp.first;
		allSources.push_back(id);
		if (townHasArrivalRoute(id)) validDests.push_back(id);
	}
	travelDestinationsCache_.clear();
	travelDestinationsCache_.reserve(allSources.size());
	for (uint32_t src : allSources) {
		auto& dsts = travelDestinationsCache_[src];
		dsts.reserve(validDests.size());
		for (uint32_t dst : validDests) {
			if (dst != src) dsts.push_back(dst);
		}
	}
	botlog::debug("[BotEngine] Built all-to-all travel destinations: {} sources × {} reachable destinations ({} towns pruned for missing boat→depot/carpet→depot route)",
		allSources.size(), validDests.size(), allSources.size() - validDests.size());
}


// Phase 8 town gate — defined further down with the other graph helpers; declared here because
// buildNpcApproachAnchors (immediately below) is compiled before that definition.
static bool botNavGraphEnabledForTown(uint32_t townId);



// ---- BOT_NAV_REALISM Phase 8 increment 1: NPC approach anchors ----
// Runtime construction, no schema and no offline builder (AzerothCore/CMaNGOS generate their
// TravelNode graph in-engine the same way). For every live NPC in a rolled-out town, precompute
// the tiles a bot may stand on to interact with it: walkable, Chebyshev <= 3 (talk range), same z,
// not creature-occupied, never a floor-change/teleport tile, and with clear line of sight to the
// NPC. That LOS check is what solves "the shopkeeper is behind a counter" — the tiles in front of
// the counter pass, the unreachable ones behind it don't.
// Nothing consumes this map yet (increment 2 adds the resolver); building it is inert.
void BotEngine::buildNpcApproachAnchors() {
	npcAnchors_.clear();
	npcNamesByTown_.clear(); // rebuilt below; a stale entry would hand out a dead NPC name
	if (g_configManager().getString(BOT_NAV_GRAPH_TOWNS).empty()) {
		return; // feature gate off — don't pay the build cost at all
	}

	constexpr int32_t APPROACH_RADIUS = 3;   // Tibia talk range
	constexpr size_t MAX_APPROACH_TILES = 6; // K
	uint32_t npcsSeen = 0, npcsAnchored = 0, npcsNoTile = 0, tilesKept = 0;

	for (const auto& npc : botcompat::npcList()) {
		if (!npc || npc->isRemoved()) {
			continue;
		}
		npcsSeen++;
		const Position npcPos = npc->getPosition();

		// Assign a town by nearest temple (same z-weighted idiom as detectNearestPOI).
		uint32_t bestTown = 0;
		int32_t bestDist = INT32_MAX;
		for (const auto& [townId, town] : g_game().map.towns.getTowns()) {
			if (!town) {
				continue;
			}
			const auto tpos = town->getTemplePosition();
			const int32_t d = std::abs(static_cast<int32_t>(npcPos.x) - static_cast<int32_t>(tpos.x))
				+ std::abs(static_cast<int32_t>(npcPos.y) - static_cast<int32_t>(tpos.y))
				+ std::abs(static_cast<int32_t>(npcPos.z) - static_cast<int32_t>(tpos.z)) * 10;
			if (d < bestDist) {
				bestDist = d;
				bestTown = townId;
			}
		}
		if (bestTown == 0 || !botNavGraphEnabledForTown(bestTown)) {
			continue; // bounds the build to towns already rolled out
		}

		// Scan the 7x7 around the NPC for legal standing tiles.
		struct Cand { Position pos; int32_t dist; };
		std::vector<Cand> cands;
		for (int32_t dx = -APPROACH_RADIUS; dx <= APPROACH_RADIUS; dx++) {
			for (int32_t dy = -APPROACH_RADIUS; dy <= APPROACH_RADIUS; dy++) {
				if (dx == 0 && dy == 0) {
					continue; // the NPC's own tile
				}
				Position cand(static_cast<uint16_t>(static_cast<int32_t>(npcPos.x) + dx),
				              static_cast<uint16_t>(static_cast<int32_t>(npcPos.y) + dy),
				              npcPos.z);
				const auto& tile = g_game().map.getTile(cand);
				if (!tile || !tile->getGround()) {
					continue;
				}
				if (tile->hasFlag(TILESTATE_BLOCKSOLID) || tile->hasFlag(TILESTATE_BLOCKPATH)) {
					continue;
				}
				if (isWalkOnFcTile(cand)) {
					continue; // never park a bot on stairs/a teleport
				}
				// LOS to the NPC — this is what rejects tiles behind a counter/wall.
				if (!g_game().map.isSightClear(cand, npcPos, true)) {
					continue;
				}
				cands.push_back({ cand, std::max(std::abs(dx), std::abs(dy)) });
			}
		}
		if (cands.empty()) {
			npcsNoTile++;
			continue; // status quo for this NPC — nothing computes approach tiles today anyway
		}
		std::sort(cands.begin(), cands.end(),
			[](const Cand& a, const Cand& b) { return a.dist < b.dist; });

		NpcAnchor anchor;
		anchor.npcPos = npcPos;
		anchor.townId = bestTown;
		for (size_t i = 0; i < cands.size() && i < MAX_APPROACH_TILES; i++) {
			anchor.approachTiles.push_back(cands[i].pos);
			tilesKept++;
		}
		npcAnchors_[npc->getName()].push_back(std::move(anchor));
		npcNamesByTown_[bestTown].push_back(npc->getName());
		npcsAnchored++;
	}

	botlog::debug("[NPC_ANCHORS] npcsSeen={} anchored={} noLegalTile={} tilesKept={} names={} towns={}",
		npcsSeen, npcsAnchored, npcsNoTile, tilesKept, npcAnchors_.size(), npcNamesByTown_.size());
}

// ---- Phase 8 increment 2: approach-tile selection with cross-tick reservations ----
// Reservations are SOFT and TTL'd (not per-tick like the lane set) because walking to a counter
// spans many ticks. Two bots therefore never target the same tile in front of a shopkeeper, and a
// crashed/aborted walk self-heals when the TTL lapses.

void BotEngine::releaseNpcApproach(uint32_t guid) {
	std::erase_if(s_approachReservations, [guid](const auto& kv) { return kv.second.guid == guid; });
}

bool BotEngine::resolveNpcApproach(const BotState& bot, const std::string& npcName,
                                   Position& outTile, bool& outIsFallback) {
	outIsFallback = false;
	auto it = npcAnchors_.find(npcName);
	if (it == npcAnchors_.end() || it->second.empty()) {
		return false;
	}
	// Same-named NPCs exist in several towns — take the instance nearest this bot.
	const NpcAnchor* best = nullptr;
	int32_t bestDist = INT32_MAX;
	for (const auto& a : it->second) {
		const int32_t d = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(a.npcPos.x))
			+ std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(a.npcPos.y))
			+ std::abs(static_cast<int32_t>(bot.currentPos.z) - static_cast<int32_t>(a.npcPos.z)) * 10;
		if (d < bestDist) {
			bestDist = d;
			best = &a;
		}
	}
	if (!best) {
		return false;
	}

	const int64_t now = OTSYS_TIME();
	auto claim = [&](const Position& p) {
		s_approachReservations[botTileKey(p)] = ApproachReservation { bot.guid, now + APPROACH_RESERVE_MS };
		outTile = p;
	};
	auto takeable = [&](const Position& p) -> bool {
		auto rit = s_approachReservations.find(botTileKey(p));
		if (rit != s_approachReservations.end() && rit->second.expiresAt > now
		    && rit->second.guid != bot.guid) {
			return false; // another bot is walking to this tile
		}
		const auto& tile = g_game().map.getTile(p);
		if (!tile) {
			return false;
		}
		const auto& occupant = tile->getTopVisibleCreature(nullptr);
		return occupant == nullptr; // someone already standing there
	};

	// Preferred: a precomputed approach tile (in talk range, LOS to the NPC), nearest first.
	for (const auto& p : best->approachTiles) {
		if (takeable(p)) {
			claim(p);
			return true;
		}
	}

	// Overflow — every proper tile is taken. Walk up to the nearest free tile within Chebyshev 5
	// even without line of sight and wait there, like a player queueing at a busy counter.
	// Deliberately never teleports.
	s_approachOverflow++;
	outIsFallback = true;
	const Position& npcPos = best->npcPos;
	for (int32_t r = 1; r <= 5; r++) {
		for (int32_t dx = -r; dx <= r; dx++) {
			for (int32_t dy = -r; dy <= r; dy++) {
				if (std::max(std::abs(dx), std::abs(dy)) != r) {
					continue; // ring only
				}
				Position p(static_cast<uint16_t>(static_cast<int32_t>(npcPos.x) + dx),
				           static_cast<uint16_t>(static_cast<int32_t>(npcPos.y) + dy), npcPos.z);
				const auto& tile = g_game().map.getTile(p);
				if (!tile || !tile->getGround()) {
					continue;
				}
				if (tile->hasFlag(TILESTATE_BLOCKSOLID) || tile->hasFlag(TILESTATE_BLOCKPATH)) {
					continue;
				}
				if (isWalkOnFcTile(p) || !takeable(p)) {
					continue;
				}
				claim(p);
				return true;
			}
		}
	}
	return false; // fully boxed in — caller keeps its existing behavior
}

// #420: see npcTravelKeywords_. Optional file: without it every town travel logs served=0 and boards, as
// before #420 (a missing file is a stale deploy, not a reason to refuse bot activation).
void BotEngine::loadNpcTravelKeywordsCsv(std::unordered_map<std::string, std::vector<std::pair<std::string, Position>>>& out) {
	out.clear();
	const std::string path = std::string(BOT_AUTHORED_DIR) + "/npc_travel_keywords.csv";
	if (!std::filesystem::exists(path)) {
		if (!csvQuiet_) {
			botlog::warn("[BOT_CSV] {} missing: town travel cannot pick a served keyword (served=0, board)", path);
		}
		return;
	}
	const auto t = BotCsvTable::load(path, { "npc", "keyword", "dest_x", "dest_y", "dest_z" }, {});
	size_t total = 0;
	for (size_t i = 0; i < t.rowCount(); i++) {
		const std::string npc = botCsvLower(t.raw(i, "npc"));
		const std::string kw = botCsvLower(t.raw(i, "keyword"));
		if (npc.empty() || kw.empty()) {
			t.fail(i, npc.empty() ? "npc" : "keyword", "empty");
		}
		const Position pos(
			static_cast<uint16_t>(t.getInt(i, "dest_x", 0, 65535)),
			static_cast<uint16_t>(t.getInt(i, "dest_y", 0, 65535)),
			static_cast<uint8_t>(t.getInt(i, "dest_z", 0, 15)));
		out[npc].emplace_back(kw, pos);
		total++;
	}
	if (!csvQuiet_) {
		botlog::debug("[BotEngine] Loaded {} NPC travel keywords for {} NPCs", total, out.size());
	}
}

std::string BotEngine::npcTravelKeywordFor(const std::string& npcName, uint32_t destTownId) const {
	const auto it = npcTravelKeywords_.find(botCsvLower(npcName));
	if (it == npcTravelKeywords_.end() || destTownId == 0) {
		return {};
	}
	auto cheb = [](const Position& a, const Position& b) {
		return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
			std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
	};
	std::string townName;
	if (const auto town = g_game().map.towns.getTown(destTownId)) {
		townName = botCsvLower(town->getName());
	}
	const auto tp = travelPositions_.find(destTownId);
	std::string best;
	int bestRank = 99;
	for (const auto& [kw, dest] : it->second) {
		int rank = 99;
		if (tp != travelPositions_.end()) {
			for (const auto& [pos, poi] : tp->second) {
				if (pos.z == dest.z && cheb(pos, dest) <= 12) {
					rank = 0; // lands on one of the town's docks / carpets / shrine stands
					break;
				}
			}
		}
		if (rank > 0 && findNearestTown(dest) == destTownId) {
			rank = 1; // lands elsewhere in that town (a carpet NPC's own landing)
		}
		if (rank == 99) {
			continue;
		}
		if (kw == townName) {
			rank -= 1; // of two keywords for one passage ("darama" / "darashia"), the town's own name
		}
		if (rank < bestRank) {
			bestRank = rank;
			best = kw;
		}
	}
	return best;
}

std::shared_ptr<Npc> BotEngine::travelDockNpc(const Position& dock, uint32_t destTownId, std::string& keyword) const {
	keyword.clear();
	if (dock.x == 0) {
		return nullptr;
	}
	std::shared_ptr<Npc> nearest;
	int32_t nearestDist = INT32_MAX;
	for (const auto& cr : Spectators().find<Npc>(dock, false, 5, 5, 5, 5)) {
		const auto npc = cr ? cr->getNpc() : nullptr;
		if (!npc || npc->getPosition().z != dock.z) {
			continue;
		}
		if (std::string kw = npcTravelKeywordFor(npc->getName(), destTownId); !kw.empty()) {
			keyword = std::move(kw);
			return npc;
		}
		const int32_t d = std::max(std::abs(static_cast<int32_t>(npc->getPosition().x) - static_cast<int32_t>(dock.x)),
			std::abs(static_cast<int32_t>(npc->getPosition().y) - static_cast<int32_t>(dock.y)));
		if (d < nearestDist) {
			nearestDist = d;
			nearest = npc;
		}
	}
	return nearest;
}

std::pair<Position, std::string> BotEngine::getTravelPosition(uint32_t townId) const {
	auto it = travelPositions_.find(townId);
	if (it != travelPositions_.end() && !it->second.empty()) {
		// Pick a random dock (e.g. 50/50 boat vs carpet). #282: never a shrine stand -- it has no
		// captain; startTravel takes those through shrineStand.
		// #291: nor a one-way carpet's exit stand (nothing lands there).
		const auto& all = it->second;
		auto isDock = [](const std::string& poi) { return poi != "shrine" && poi != "carpet_exit"; };
		int32_t docks = 0;
		for (const auto& e : all) {
			docks += isDock(e.second) ? 1 : 0;
		}
		if (docks > 0) {
			int32_t pick = uniform_random(0, docks - 1);
			for (const auto& e : all) {
				if (isDock(e.second) && pick-- == 0) {
					return e;
				}
			}
		}
	}
	return {Position(), "boat"};
}

Position BotEngine::shrineStand(uint32_t townId) const {
	if (auto it = travelPositions_.find(townId); it != travelPositions_.end()) {
		for (const auto& [pos, poi] : it->second) {
			if (poi == "shrine") {
				return pos;
			}
		}
	}
	return Position();
}

Position BotEngine::exitStand(uint32_t townId) const {
	if (auto it = travelPositions_.find(townId); it != travelPositions_.end()) {
		for (const auto& [pos, poi] : it->second) {
			if (poi == "carpet_exit") {
				return pos;
			}
		}
	}
	return Position();
}

bool BotEngine::hasTravelAccess(uint32_t townId) const {
	auto it = travelPositions_.find(townId);
	return it != travelPositions_.end() && !it->second.empty();
}

std::string BotEngine::travelArrivalPOI(const BotState& bot, const char* side) {
	if (auto it = s_travelDestPOI.find(bot.guid); it != s_travelDestPOI.end()) {
		return it->second;
	}
	// No pick recorded: the bot was restored as TRAVELING after a restart (startTravel never ran in
	// this process). The old default "boat" handed a bot standing on Farmine's or Kazordoon's carpet
	// dock the boat~depot route, 6-15 floors away, and the follower fast-forwarded through it.
	const TravelDockHit hit = nearestTravelDock(bot.townId, bot.currentPos);
	const std::string best = hit.found ? hit.poi : std::string("boat");
	s_travelDestPOI[bot.guid] = best;
	botlog::debug("[TRAVEL_ARRIVE_POI] bot='{}' town={} {} inferred={} at=({},{},{}) dock=({},{},{})", bot.name,
		bot.townId, side, best, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, hit.pos.x, hit.pos.y, hit.pos.z);
	return best;
}

BotEngine::TravelDockHit BotEngine::nearestTravelDock(uint32_t townId, const Position& at) const {
	TravelDockHit hit;
	int32_t bestD = INT32_MAX;
	if (auto it = travelPositions_.find(townId); it != travelPositions_.end()) {
		for (const auto& [pos, poi] : it->second) {
			if (poi == "shrine" || poi == "carpet_exit") {
				continue; // #282/#291: a dock, i.e. somewhere a captain boards and lands
			}
			const int32_t cheb = std::max(std::abs(static_cast<int32_t>(pos.x) - static_cast<int32_t>(at.x)),
			                              std::abs(static_cast<int32_t>(pos.y) - static_cast<int32_t>(at.y)));
			const int32_t floors = std::abs(static_cast<int32_t>(pos.z) - static_cast<int32_t>(at.z));
			const int32_t d = cheb + 50 * floors;
			if (d < bestD) {
				bestD = d;
				hit.pos = pos;
				hit.poi = poi;
				hit.cheb = cheb;
				hit.floors = floors;
				hit.found = true;
			}
		}
	}
	return hit;
}

// Forward declaration — defined alongside applyBotForgeTiers below; used by the
// one-shot sanity dump at the end of loadEquipmentData.

void BotEngine::equipBot(BotState& bot, bool preserveBackpack) {
	auto player = bot.getPlayer();
	if (!player) return;

	// Reload reactivation keeps the bag the bot already carries (loot, produced runes, fish).
	// Only a bot that HAS a backpack keeps it; a missing one is created as on first activation.
	const bool keepBag = preserveBackpack && player->getInventoryItem(CONST_SLOT_BACKPACK) != nullptr;

	// The engine base vocation, from the vocation id. NOT voc->getBaseId(): Crystal gives the
	// monk baseid 5, so every monk missed its equipment.csv rows (keyed 9), its supplies and its
	// imbuements ("EQUIP: No equipment data ... baseVoc=5").
	const uint32_t baseVoc = getBaseVocation(static_cast<uint8_t>(player->getVocationId()));
	// #197: the row is the HIGHEST one at or below the bot's level (clamp 2000), so a vocation can
	// be authored as level bands (monks: one row per band) instead of 500 dense rows. Vocations
	// 1-4 have a row for every level 1..500 plus endgame band rows at 900 and 1300 (#476), so a
	// level-700 knight walks down to its level-500 row and a level-1500 one to its 1300 row.
	// #476: the clamp was 1200, which hid every row above it once bots reached level 1800; it only
	// bounds the walk-down loop, so it sits above the highest bot level (generate.py LEVEL_TIERS).
	uint32_t level = std::min(static_cast<uint32_t>(player->getLevel()), 2000u);
	auto it = equipmentData_.end();
	uint32_t rowLevel = 0;
	for (uint32_t lv = level; lv >= 1; --lv) {
		it = equipmentData_.find(lv * 10 + baseVoc);
		if (it != equipmentData_.end()) {
			rowLevel = lv;
			break;
		}
	}
	if (it == equipmentData_.end()) {
		botlog::debug("[BotEngine] EQUIP: No equipment data for '{}' (lv={}, baseVoc={}, key={})",
			player->getName(), level, baseVoc, level * 10 + baseVoc);
		return;
	}
	level = std::min(level, rowLevel); // the log below keeps printing the row actually used

	BotEquipment eq = it->second;
	if (baseVoc == BOT_BASE_VOC_MONK) {
		applyMonkGearVariants(eq, player->getGUID());
		// Fist weapons are dual-wield: the shield hand stays empty. Clear anything left there.
		if (auto offHand = player->getInventoryItem(CONST_SLOT_RIGHT); offHand && eq.shield == 0) {
			g_game().internalRemoveItem(offHand);
		}
	}

	struct SlotDef { Slots_t slot; uint16_t itemId; const char* name; };
	SlotDef slots[] = {
		{CONST_SLOT_HEAD, eq.head, "head"},
		{CONST_SLOT_ARMOR, eq.armor, "armor"},
		{CONST_SLOT_LEGS, eq.legs, "legs"},
		{CONST_SLOT_FEET, eq.feet, "feet"},
		{CONST_SLOT_LEFT, eq.weapon, "weapon"},      // weapon in left hand
		{CONST_SLOT_RIGHT, eq.shield, "shield"},     // shield in right hand
		{CONST_SLOT_BACKPACK, eq.backpack, "backpack"},
		// #197: monks wear the harmony amulet (level 8, no charges, no decay). Engine-side rather
		// than a CSV column: the strict CSV reader would need every existing row rewritten.
		{CONST_SLOT_NECKLACE, static_cast<uint16_t>(baseVoc == BOT_BASE_VOC_MONK && player->getLevel() >= 8 ? ITEM_BOT_MONK_AMULET : 0), "neck"},
	};

	int updated = 0;
	for (auto& s : slots) {
		if (s.itemId == 0) continue;
		if (keepBag && s.slot == CONST_SLOT_BACKPACK) continue; // replacing it destroys the contents
		auto existing = player->getInventoryItem(s.slot);
		if (existing && existing->getID() == s.itemId) continue; // already correct

		// Remove existing item in slot
		if (existing) {
			g_game().internalRemoveItem(existing);
		}

		// Create and assign new item
		auto item = Item::CreateItem(s.itemId, 1);
		if (item) {
			player->addThing(static_cast<int32_t>(s.slot), item);
			// Verify it was actually placed
			auto verify = player->getInventoryItem(s.slot);
			if (verify && verify->getID() == s.itemId) {
				updated++;
			} else {
				botlog::debug("[BotEngine] EQUIP: addThing failed for '{}' slot={} item={}",
					player->getName(), s.name, s.itemId);
			}
		} else {
			botlog::debug("[BotEngine] EQUIP: CreateItem failed for '{}' slot={} item={}",
				player->getName(), s.name, s.itemId);
		}
	}

	if (updated > 0) {
		botlog::debug("[BotEngine] Equipped {} items for '{}' (lv={}, baseVoc={})",
			updated, player->getName(), level, baseVoc);
	}

	// Universal dwarven ring (active form, 3099) — all bots, every voc/level. The engine's
	// ItemTransformationMap force-normalizes CreateItem(3099) to the de-equip form 3097, so
	// we create it, place it in the slot, then transform IN PLACE to the active 3099
	// (Game::transformItem uses setID for same-type items — no revert, the same path real
	// players take on equip). Its 1h decay is then frozen permanently by the bot guard in
	// Decay::startDecay (timer never hits 0 / vanishes). Idempotent: 3099 is a stable fixed
	// point (no transformEquipTo) so re-activation skips and reload won't ping-pong it.
	{
		auto ringSlot = player->getInventoryItem(CONST_SLOT_RING);
		if (!ringSlot || ringSlot->getID() != ITEM_DWARVEN_RING_ACTIVATED) {
			if (ringSlot) {
				g_game().internalRemoveItem(ringSlot);
			}
			auto ring = Item::CreateItem(ITEM_DWARVEN_RING_ACTIVATED, 1); // normalized to 3097
			if (ring) {
				player->addThing(static_cast<int32_t>(CONST_SLOT_RING), ring);
				auto placed = player->getInventoryItem(CONST_SLOT_RING);
				if (placed && placed->getID() != ITEM_DWARVEN_RING_ACTIVATED) {
					g_game().transformItem(placed, ITEM_DWARVEN_RING_ACTIVATED); // in-place -> active form
				}
				auto verify = player->getInventoryItem(CONST_SLOT_RING);
				if (!verify || verify->getID() != ITEM_DWARVEN_RING_ACTIVATED) {
					botlog::debug("[BotEngine] RING: dwarven ring failed to equip for '{}' (got {})",
						player->getName(), verify ? verify->getID() : 0);
				}
			}
		}
	}

	// Load ammo into quiver if present and empty
	auto shieldItem = player->getInventoryItem(CONST_SLOT_RIGHT);
	if (shieldItem && shieldItem->isQuiver()) {
		auto container = shieldItem->getContainer();
		if (container && container->empty()) {
			auto ammo = Item::CreateItem(35901, 100); // 100x diamond arrow (non-decaying)
			if (ammo) {
				g_game().internalAddItem(container, ammo, INDEX_WHEREEVER);
				botlog::debug("[BotEngine] Added 100 diamond arrows to quiver for '{}'", player->getName());
			}
		}
	}

	// Wipe the backpack to clear accumulated junk (quest items like Ewer with Holy
	// Water from Lion's Rock, looted clutter, etc.) so the seed blocks below produce
	// a deterministic loadout every activation. Bots use bank balance for shop
	// purchases (set to 100000 in bot_players_setup.sql), so destroying the bag's
	// gold/loot is fine. Runes re-seed immediately below (empty() guard now satisfied),
	// exercise weapons re-seed at max 14400 charges via the per-id findItemOfType guard.
	// Only fires from activateBot. The reload-reactivate path passes preserveBackpack, so
	// /cavebot reload no longer empties every bag (#48).
	// NOT from wakeBot — hibernation preserves the Player object as-is via the
	// hibernationPool_ fast-path, so the bag persists across proximity/teleport wakes.
	if (!keepBag) {
		auto bpExisting = player->getInventoryItem(CONST_SLOT_BACKPACK);
		if (bpExisting) {
			g_game().internalRemoveItem(bpExisting);  // destroys container + all sub-items
		}
		auto fresh = Item::CreateItem(2854, 1);  // standard backpack (items.xml:5931)
		if (fresh) {
			player->addThing(static_cast<int32_t>(CONST_SLOT_BACKPACK), fresh);
			// Refresh the cast-viewer openContainers[0] entry — the old backpack's
			// shared_ptr held there was just invalidated. See player.cpp:12544
			// (setCastBroadcasting) for the broadcast-enable side of the same hook.
			if (player->isCastBroadcasting()) {
				const auto &freshBp = player->getBackpack();
				if (freshBp) {
					player->addContainer(0, freshBp);
				}
			}
		}
	}

	// Load runes into backpack if present and empty
	auto bpItem = player->getInventoryItem(CONST_SLOT_BACKPACK);
	if (bpItem) {
		auto bpContainer = bpItem->getContainer();
		// The runes and the training weapons lie in a bag of their own, so the backpack itself keeps room for loot and
		// rewards. A kept backpack from before has them loose; what it already holds stays where it is.
		std::shared_ptr<Container> gearBag;
		if (bpContainer) {
			if (bpContainer->empty()) {
				const auto bag = Item::CreateItem(2854, 1);
				if (bag && g_game().internalAddItem(bpContainer, bag, INDEX_WHEREEVER) == RETURNVALUE_NOERROR) {
					gearBag = bag->getContainer();
				}
			} else {
				gearBag = botGearBag(bpContainer);
			}
		}
		const auto stow = [&](const std::shared_ptr<Item>& item) {
			return item && ((gearBag && g_game().internalAddItem(gearBag, item, INDEX_WHEREEVER) == RETURNVALUE_NOERROR)
				|| g_game().internalAddItem(bpContainer, item, INDEX_WHEREEVER) == RETURNVALUE_NOERROR);
		};
		if (bpContainer && (gearBag ? gearBag->empty() : bpContainer->empty())) {
			// Add 1 of each rune — charges never consumed for bots (isBotPlayer check in spells.cpp)
			// 3180 = magic wall rune (BOT_PVP_REALISM: level 32 + ML 9 gate enforced at cast time).
			// 3165 = paralyze rune (gang-PK: ED-only, level 54 + ML 18, fired at a fleeing victim).
			for (const uint16_t runeId : kSeededRuneIds) {
				stow(Item::CreateItem(runeId, 1));
			}
			botlog::debug("[BotEngine] Added runes (ava/gfb/sd/mwall/para) to backpack for '{}'", player->getName());
		}

		// Ensure-present (idempotent): backpacks stocked before the paralyze rune existed are
		// skipped by the empty() guard above — top them up so every bot has a paralyze rune
		// for the gang-PK ED behavior. Per-id check mirrors the Lasting Exercise pattern.
		if (bpContainer && g_game().findItemOfType(player, 3165, true, -1) == nullptr) {
			stow(Item::CreateItem(3165, 1));
		}

		// Lasting Exercise weapons for Adv Stone Mode 2 dwell. Per-id idempotent so we
		// never duplicate on re-activation. 14400 charges = ~8h of continuous training;
		// daily server restart re-creates them at max.
		if (bpContainer) {
			int added = 0;
			for (uint16_t weaponId : kLastingExerciseIds) {
				if (g_game().findItemOfType(player, weaponId, true, -1) != nullptr) continue;
				auto weapon = Item::CreateItem(weaponId, 1);
				if (!weapon) continue;
				weapon->setAttribute(ItemAttribute_t::CHARGES, static_cast<int64_t>(kLastingExerciseCharges));
				if (stow(weapon)) {
					++added;
				}
			}
			if (added > 0) {
				botlog::debug("[BotEngine] Added {} Lasting Exercise weapons to '{}'", added, player->getName());
			}
		}

		// ---- BOT_SUPPLY_REALISM: nested supply bag ----
		//
		// Why NESTED and not just more items at top level: the main backpack (2854) holds exactly
		// 20 (items.xml containersize), and an overflowing addItem falls through to
		// internalAddItem(tile, ..., FLAG_NOLIMIT), which bypasses the client stack cap and piles
		// items on one sqm forever. With the gear bag above (5 runes + 8 Lasting Exercise
		// weapons) the two bags are all a fresh backpack holds: 18 slots stay free for what the
		// bots PRODUCE, loot or get as a reward.
		//
		// It holds INPUTS ONLY. Pre-seeding output stacks in here would be inert: queryDestination
		// (player.cpp) dequeues the MAIN backpack first, scans only its direct item list, and
		// takes its free-slot fallback before the nested bag is ever reached — so produced items
		// land at top level regardless. What actually prevents litter is spare slots: conjured
		// runes, fish, flasks and paladin ammo are 4-5 types, each then stacking to 100.
		//
		// No idempotency guard by id: this whole block runs after the unconditional backpack
		// wipe. Do NOT "fix" that with findItemOfType(player, 2854, ...) — it would match the
		// OUTER backpack, since both are the same item. A preserved bag (keepBag) already
		// holds its supply bag from the activation that built it, so it is not re-added.
		if (bpContainer && !keepBag) {
			auto supplyBag = Item::CreateItem(2854, 1);
			if (supplyBag && g_game().internalAddItem(bpContainer, supplyBag, INDEX_WHEREEVER) == RETURNVALUE_NOERROR) {
				if (const auto& bag = supplyBag->getContainer()) {
					auto seed = [&](uint16_t id, uint16_t count) {
						if (auto item = Item::CreateItem(id, count)) {
							g_game().internalAddItem(bag, item, INDEX_WHEREEVER);
						}
					};
					// Fishing: rod + one worm. Both are infinite for bots — the worm is never
					// consumed thanks to the isBotPlayer guard in fishing.lua, and its presence is
					// also what makes that script's addSkillTries branch fire.
					seed(3483, 1);   // fishing rod
					seed(3492, 1);   // worm
					// Conjuring: blank rune, likewise never consumed (guard in register_spells.lua).
					seed(3147, 1);   // blank rune
					// Food. Never consumed (guard in foods.lua). Loops the SAME array the picker
					// uses, because two hand-maintained lists silently drifted: the picker rolled
					// cheese/meat that were never seeded, and tryEatFood re-arms its 60s interval
					// before checking inventory, so half of all attempts burned the window doing
					// nothing. The nested bag has ample room, so seeding all of them is free.
					for (uint16_t foodId : kBotFoods) {
						seed(foodId, 1);
					}
					// Potions for this bot's vocation/level. Never consumed (guard in potions.lua),
					// but the empty flask IS created for real and stacks at top level.
					// Mirrors the gating in potions.lua so a bot never carries one it cannot drink.
					const uint32_t lvl = player->getLevel();
					if (baseVoc == 4) {                       // knight
						seed(lvl >= 200 ? 23375 : lvl >= 130 ? 7643 : lvl >= 80 ? 239 : lvl >= 50 ? 236 : 266, 1);
						seed(lvl >= 50 ? 237 : 268, 1);
					} else if (baseVoc == BOT_BASE_VOC_MONK) { // #197 monk: never 239/7643/23375/23373
						seed(lvl >= 50 ? 236 : 266, 1);           // health / strong health
						if (lvl >= 80) {
							seed(lvl >= 130 ? 23374 : 7642, 1);   // great / ultimate spirit
						}
						seed(lvl >= 80 ? 238 : lvl >= 50 ? 237 : 268, 1);
					} else if (baseVoc == 3) {                // paladin
						seed(lvl >= 130 ? 23374 : lvl >= 80 ? 7642 : lvl >= 50 ? 236 : 266, 1);
						seed(lvl >= 80 ? 238 : lvl >= 50 ? 237 : 268, 1);
					} else {                                  // sorcerer / druid
						seed(266, 1);
						seed(lvl >= 130 ? 23373 : lvl >= 80 ? 238 : lvl >= 50 ? 237 : 268, 1);
					}
					// The bot's signature conjure output, pre-seeded so repeated casts merge into
					// one stack instead of taking a fresh slot each time. Sorc/druid picks are
					// usually already at top level; paladins need theirs here.
					if (auto idx = guidToIndex_.find(player->getGUID()); idx != guidToIndex_.end()) {
						if (const auto* cs = signatureConjure(bots_[idx->second])) {
							if (g_game().findItemOfType(player, cs->conjureId, true, -1) == nullptr) {
								seed(cs->conjureId, 1);
							}
						}
					}
				}
			}
			// Free-slot + capacity assertion. A silent overflow is exactly what this seeding is
			// designed to prevent, so make the margin visible rather than assumed. Capacity is a
			// mechanically DIFFERENT failure mode from slots — Player::queryAdd rejects on weight
			// with open slots, and bots carry no HasInfiniteCapacity flag.
			const size_t topFree = bpContainer->capacity() > bpContainer->size()
				? bpContainer->capacity() - bpContainer->size() : 0;
			if (topFree < 3) {
				botlog::debug("[BotSupply] '{}' has only {} free top-level slot(s) after seeding — "
				                "produced items may spill to the ground", player->getName(), topFree);
			}
		}
	}

	// Apply permanent tier-3 ("Powerful") imbuements to bots level >= 50.
	// Idempotent — skips items whose imbuement slots are already populated.
	if (player->getLevel() >= 50) {
		applyBotImbuements(player, baseVoc);
	}

	// Apply level-scaled forge tier to weapon/head/armor/legs/feet.
	// No-op for bots under level 150 (tier 0) and for non-classifiable items.
	applyBotForgeTiers(player);
}

// Apply tier-3 ("Powerful") imbuements to all imbuable slots on a bot's equipped gear.
// Priority per slot: Critical (Strike III) -> Life Leech (Vampirism III) -> vocation-appropriate.
// Honors items.xml category/tier acceptance (hasImbuementType) and prevents duplicate categories.
// Uses duration 0xFFFFFF (~194 days of in-combat decay ticks — effectively permanent for any
// plausible server uptime). Skips ImbuementDecay registration so the 1Hz scheduler stays idle
// for these effectively-permanent items. Stat add/remove on item swap is handled by the existing
// postRemove/postAddNotification -> onPlayerDe/Equip MoveEvent chain (movement.cpp:559,660).
void BotEngine::applyBotImbuements(const std::shared_ptr<Player>& player, uint32_t baseVoc) {
	// Tier-3 imbuement IDs are discovered once per .so load via a static cache.
	// imbuements.xml currently has 69 sequential entries (1..69). Cap at 69 to avoid
	// the off-by-one "Imbuement 70 not found" warning from getImbuement.
	// Map: category id -> imbuement id (tier 3). First match wins (cat 0 = elemental damage
	// has 5 entries but we never use it as a priority, so the ambiguity is harmless).
	static const std::unordered_map<uint16_t, uint16_t> tier3IdByCategory = [] {
		std::unordered_map<uint16_t, uint16_t> out;
		for (uint16_t id = 1; id <= 69; ++id) {
			Imbuement* imb = g_imbuements().getImbuement(id);
			if (!imb) continue;
			if (imb->getBaseID() != 3) continue;
			uint16_t catId = imb->getCategory();
			if (out.find(catId) == out.end()) {
				out[catId] = id;
			}
		}
		botlog::debug("[BotEngine] Discovered {} tier-3 imbuement categories", out.size());
		return out;
	}();
	if (tier3IdByCategory.empty()) {
		return;
	}

	// Category constants (mirror data/XML/imbuements.xml <category> ids).
	constexpr uint16_t CAT_ELEMENTAL_DAMAGE = 0;
	constexpr uint16_t CAT_LIFE_LEECH       = 1;
	constexpr uint16_t CAT_MANA_LEECH       = 2;
	constexpr uint16_t CAT_CRITICAL         = 3;
	constexpr uint16_t CAT_PROT_DEATH       = 4;
	constexpr uint16_t CAT_PROT_EARTH       = 5;
	constexpr uint16_t CAT_PROT_FIRE        = 6;
	constexpr uint16_t CAT_PROT_ICE         = 7;
	constexpr uint16_t CAT_PROT_ENERGY      = 8;
	constexpr uint16_t CAT_PROT_HOLY        = 9;
	constexpr uint16_t CAT_SPEED            = 10;
	constexpr uint16_t CAT_SKILL_AXE        = 11;
	constexpr uint16_t CAT_SKILL_SWORD      = 12;
	constexpr uint16_t CAT_SKILL_CLUB       = 13;
	constexpr uint16_t CAT_SKILL_SHIELD     = 14;
	constexpr uint16_t CAT_SKILL_DISTANCE   = 15;
	constexpr uint16_t CAT_SKILL_MAGIC      = 16;
	constexpr uint16_t CAT_SKILL_FIST       = 18;
	(void)CAT_ELEMENTAL_DAMAGE;

	// All-protections list — used as armor/legs/shield fallback after lifeleech/critical.
	const std::vector<uint16_t> ALL_PROTECTIONS = {
		CAT_PROT_DEATH, CAT_PROT_EARTH, CAT_PROT_FIRE, CAT_PROT_ICE, CAT_PROT_ENERGY, CAT_PROT_HOLY
	};

	auto buildSlotPriority = [&](uint32_t voc, Slots_t slot) -> std::vector<uint16_t> {
		const bool isKnight  = (voc == 4);
		const bool isPaladin = (voc == 3);
		const bool isMage    = (voc == 1 || voc == 2);
		const bool isMonk    = (voc == BOT_BASE_VOC_MONK); // #197: Punch (fist skill, category 18)

		std::vector<uint16_t> p;
		auto pushHead = [&]() { p.push_back(CAT_CRITICAL); p.push_back(CAT_LIFE_LEECH); };

		if (slot == CONST_SLOT_LEFT) { // weapon
			pushHead();
			if (isKnight) {
				p.push_back(CAT_MANA_LEECH); // #515 round 2: before skills (real EKs run Void)
				p.push_back(CAT_SKILL_SWORD);
				p.push_back(CAT_SKILL_AXE);
				p.push_back(CAT_SKILL_CLUB);
			} else if (isPaladin) {
				p.push_back(CAT_SKILL_DISTANCE);
				p.push_back(CAT_MANA_LEECH);
			} else if (isMage) {
				p.push_back(CAT_MANA_LEECH);
				p.push_back(CAT_SKILL_MAGIC);
			} else if (isMonk) {
				p.push_back(CAT_SKILL_FIST);
				p.push_back(CAT_MANA_LEECH);
			}
		} else if (slot == CONST_SLOT_HEAD) {
			pushHead();
			if (isKnight) {
				p.push_back(CAT_SKILL_SWORD);
				p.push_back(CAT_SKILL_AXE);
				p.push_back(CAT_SKILL_CLUB);
				p.push_back(CAT_SKILL_SHIELD);
				p.push_back(CAT_MANA_LEECH);
			} else if (isPaladin) {
				p.push_back(CAT_SKILL_DISTANCE);
				p.push_back(CAT_MANA_LEECH);
			} else if (isMage) {
				p.push_back(CAT_MANA_LEECH);
				p.push_back(CAT_SKILL_MAGIC);
			} else if (isMonk) {
				p.push_back(CAT_SKILL_FIST);
				p.push_back(CAT_MANA_LEECH);
			}
		} else if (slot == CONST_SLOT_ARMOR || slot == CONST_SLOT_LEGS) {
			pushHead();
			for (auto c : ALL_PROTECTIONS) p.push_back(c);
		} else if (slot == CONST_SLOT_FEET) {
			pushHead();
			p.push_back(CAT_SPEED);
		} else if (slot == CONST_SLOT_RIGHT) { // shield
			pushHead();
			p.push_back(CAT_SKILL_SHIELD);
			for (auto c : ALL_PROTECTIONS) p.push_back(c);
		}
		return p;
	};

	const Slots_t inventorySlots[] = {
		CONST_SLOT_HEAD, CONST_SLOT_ARMOR, CONST_SLOT_LEGS,
		CONST_SLOT_FEET, CONST_SLOT_LEFT, CONST_SLOT_RIGHT,
	};

	constexpr uint32_t BOT_IMBUE_DURATION = 0xFFFFFF;
	uint32_t totalApplied = 0;
	for (auto slot : inventorySlots) {
		auto item = player->getInventoryItem(slot);
		if (!item) continue;
		const uint8_t slotCount = item->getImbuementSlot();
		if (slotCount == 0) continue;

		const auto priorities = buildSlotPriority(baseVoc, slot);
		if (priorities.empty()) continue;

		for (uint8_t subIdx = 0; subIdx < slotCount; ++subIdx) {
			ImbuementInfo existing;
			if (item->getImbuementInfo(subIdx, &existing) && existing.imbuement) {
				continue; // slot already populated (persisted across reload)
			}
			for (uint16_t catId : priorities) {
				auto idIt = tier3IdByCategory.find(catId);
				if (idIt == tier3IdByCategory.end()) continue;
				const uint16_t imbId = idIt->second;
				if (item->hasImbuementCategoryId(catId)) continue;
				if (!item->hasImbuementType(static_cast<ImbuementTypes_t>(catId), 3)) continue;
				Imbuement* imb = g_imbuements().getImbuement(imbId);
				if (!imb) continue;
				if (item->getParent() == player) {
					player->addItemImbuementStats(imb);
				}
				item->setImbuement(subIdx, imbId, BOT_IMBUE_DURATION);
				++totalApplied;
				break;
			}
		}
	}

	if (totalApplied > 0) {
		botlog::debug("[BotEngine] Applied {} powerful imbuements to '{}' (lv={}, baseVoc={})",
			totalApplied, player->getName(), player->getLevel(), baseVoc);
	}
}

// ============================================================================
// #515 hunt-aware protection imbuements
//
// A real team re-imbues for the hunt: Soul War players run 2x energy protection in Furious Crater,
// death/fire in Claustrophobic Inferno, holy/ice in Mirrored Nightmare. Bots carried one fixed
// order (death first) everywhere, so a Furious Crater EK took Cloak of Terror energy beams
// (1100-1350, up to ~3100) with 0 % energy protection. The profile comes from the datapack's own
// monster Lua (`monster.attacks`, `type = COMBAT_X`, chance / interval / min / max), so every hunt
// gets one without authored data: the script's targets, or (attack-all scripts such as Soul War)
// the monsters standing around its patrol waypoints when the hunt starts.
// ============================================================================

namespace {
// index 0 physical, 1 death, 2 earth, 3 fire, 4 ice, 5 energy, 6 holy
constexpr const char* kProtElemName[7] = { "physical", "death", "earth", "fire", "ice", "energy", "holy" };
constexpr uint16_t kProtCatByElem[7] = { 0, 4, 5, 6, 7, 8, 9 }; // imbuements.xml protection categories
inline bool isProtCategory(uint16_t cat) { return cat >= 4 && cat <= 9; }

int elemIndexFromCombat(std::string_view t) {
	if (t == "COMBAT_PHYSICALDAMAGE") return 0;
	if (t == "COMBAT_DEATHDAMAGE") return 1;
	if (t == "COMBAT_EARTHDAMAGE") return 2;
	if (t == "COMBAT_FIREDAMAGE") return 3;
	if (t == "COMBAT_ICEDAMAGE") return 4;
	if (t == "COMBAT_ENERGYDAMAGE") return 5;
	if (t == "COMBAT_HOLYDAMAGE") return 6;
	return -1; // lifedrain / manadrain / drown / healing: no protection imbuement for those
}

// `key = <number>` inside one attack line; false if absent.
bool luaLineNumber(std::string_view line, std::string_view key, double& out) {
	size_t at = 0;
	while ((at = line.find(key, at)) != std::string_view::npos) {
		const bool startOk = at == 0 || !(std::isalnum(static_cast<unsigned char>(line[at - 1])) || line[at - 1] == '_');
		size_t p = at + key.size();
		while (p < line.size() && line[p] == ' ') ++p;
		if (startOk && p < line.size() && line[p] == '=') {
			++p;
			while (p < line.size() && line[p] == ' ') ++p;
			const size_t e = line.find_first_of(",} ", p);
			const std::string num(line.substr(p, (e == std::string_view::npos ? line.size() : e) - p));
			char* end = nullptr;
			const double v = std::strtod(num.c_str(), &end);
			if (end != num.c_str()) {
				out = v;
				return true;
			}
		}
		at = p;
	}
	return false;
}
} // namespace

void BotEngine::buildMonsterDamageProfiles() {
	namespace fs = std::filesystem;
	monsterDmg_.clear();
	huntProt_.clear();
	const std::string dir = g_configManager().getString(DATA_DIRECTORY) + "/monster";
	std::error_code ec;
	if (!fs::exists(dir, ec)) {
		botlog::warn("[HUNT_PROT] monster dir '{}' not found: hunt-aware protections off", dir);
		return;
	}
	const auto t0 = std::chrono::steady_clock::now();
	size_t files = 0;
	for (const auto& entry : fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
		if (!entry.is_regular_file() || entry.path().extension() != ".lua") continue;
		std::ifstream in(entry.path());
		if (!in.is_open()) continue;
		++files;
		std::string name;
		std::array<double, 7> dmg {};
		bool inAttacks = false;
		std::string line;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (name.empty()) {
				const auto c = line.find("createMonsterType(\"");
				if (c != std::string::npos) {
					const auto b = c + 19;
					const auto e = line.find('"', b);
					if (e != std::string::npos) name = asLowerCaseString(line.substr(b, e - b));
				}
				continue;
			}
			if (!inAttacks) {
				if (line.find("monster.attacks") == 0 && line.find('{') != std::string::npos) inAttacks = true;
				continue;
			}
			if (!line.empty() && line[0] == '}') break; // end of the attacks table
			int elem = -1;
			const auto tp = line.find("type = COMBAT_");
			if (tp != std::string::npos) {
				const auto te = line.find_first_of(", }", tp + 7);
				elem = elemIndexFromCombat(std::string_view(line).substr(tp + 7, (te == std::string::npos ? line.size() : te) - (tp + 7)));
			} else if (line.find("\"melee\"") != std::string::npos) {
				elem = 0;
			}
			if (elem < 0) continue;
			double interval = 2000, chance = 100, mn = 0, mx = 0;
			luaLineNumber(line, "interval", interval);
			luaLineNumber(line, "chance", chance);
			luaLineNumber(line, "minDamage", mn);
			luaLineNumber(line, "maxDamage", mx);
			if (interval <= 0) interval = 2000;
			const double avg = (std::abs(mn) + std::abs(mx)) / 2.0;
			dmg[elem] += std::clamp(chance, 0.0, 100.0) / 100.0 * avg * 1000.0 / interval;
		}
		if (!name.empty()) monsterDmg_[name] = dmg;
	}
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	botlog::debug("[HUNT_PROT] parsed {} monster files -> {} damage profiles in {} ms", files, monsterDmg_.size(), ms);
}

const BotEngine::HuntProtProfile& BotEngine::huntProtProfile(const HuntScript& script) {
	auto& prof = huntProt_[script.id];
	if (prof.ready || monsterDmg_.empty() || prof.tries >= 5) return prof;

	// Monster names, weighted by how many of each stand in the spawn.
	std::unordered_map<std::string, uint32_t> seen;
	if (!script.targetNames.empty()) {
		for (const auto& tn : script.targetNames) seen[asLowerCaseString(tn)] = 1;
	} else if (!script.patrolWaypoints.empty()) {
		std::unordered_set<uint32_t> counted;
		const size_t n = script.patrolWaypoints.size();
		const size_t step = std::max<size_t>(1, n / 24);
		for (size_t i = 0; i < n; i += step) {
			const Position& wp = script.patrolWaypoints[i].pos;
			for (const auto& c : Spectators().find<Monster>(wp, false, 8, 8, 6, 6)) {
				auto m = c->getMonster();
				if (!m || m->isRemoved() || m->getMaster() || c->getPosition().z != wp.z) continue;
				if (!counted.insert(m->getID()).second) continue;
				seen[asLowerCaseString(m->getName())]++;
			}
		}
	}
	std::array<double, 7> sum {};
	std::string names;
	for (const auto& [nm, cnt] : seen) {
		const auto it = monsterDmg_.find(nm);
		if (it == monsterDmg_.end()) continue;
		for (int e = 0; e < 7; ++e) sum[e] += it->second[e] * cnt;
		if (names.size() < 160) names += fmt::format("{}{}x{}", names.empty() ? "" : ",", nm, cnt);
	}
	double elemTotal = 0;
	for (int e = 1; e < 7; ++e) elemTotal += sum[e];
	if (elemTotal <= 0) {
		++prof.tries; // nothing (elemental) seen yet: an emptied spawn; sample again next hunt start
		return prof;
	}
	int first = 0, second = 0;
	for (int e = 1; e < 7; ++e) {
		if (first == 0 || sum[e] > sum[first]) { second = first; first = e; }
		else if (second == 0 || sum[e] > sum[second]) second = e;
	}
	prof.cat1 = kProtCatByElem[first];
	const double share2 = second ? sum[second] / elemTotal : 0.0;
	prof.cat2 = share2 >= 0.10 ? kProtCatByElem[second] : 0;
	prof.cat2Strong = share2 >= 0.35;
	{
		double all = 0;
		for (int e = 0; e < 7; ++e) all += sum[e];
		prof.physDeathShare = all > 0 ? (sum[0] + sum[1]) / all : 0.0;
	}
	prof.ready = true;
	std::string shares;
	for (int e = 0; e < 7; ++e) {
		if (sum[e] <= 0) continue;
		shares += fmt::format("{}{}:{:.0f}", shares.empty() ? "" : ",", kProtElemName[e], sum[e]);
	}
	botlog::debug("[HUNT_PROT] profile script={} '{}' prot={}{}{} dmgPerSec={} share1={:.0f}% share2={:.0f}% monsters={}",
		script.id, script.name, kProtElemName[first], prof.cat2 ? "," : "", prof.cat2 ? kProtElemName[second] : "",
		shares, sum[first] * 100.0 / elemTotal, share2 * 100.0, names);
	return prof;
}

// #515 round 2: knights carry mana leech (real EKs run Void on weapon/helmet). The fixed slot order
// (crit, life leech, then three melee skills) left it 6th, so it never landed: a 1742 EK in Soul War
// 2095 ran to 0 % mana under Courage Leech drain, could not cast, and died (BOT_MANA_DEATH). Weapon
// first, else helmet; a free sub-slot if any, else the lowest skill imbuement (sword/axe/club/shield)
// is swapped out. Knights cannot drink great/ultimate mana potions (potions.lua), so leech is their
// only real mana sustain beyond strong mana potions.
static void ensureKnightManaLeech(BotState& bot, const std::shared_ptr<Player>& player) {
	if (!player || player->getVocation() == nullptr || player->getVocation()->getBaseId() != 4) return;
	constexpr uint16_t CAT_MANA_LEECH = 2;
	static const uint16_t manaLeechId = [] {
		for (uint16_t id = 1; id <= 69; ++id) {
			Imbuement* imb = g_imbuements().getImbuement(id);
			if (imb && imb->getBaseID() == 3 && imb->getCategory() == CAT_MANA_LEECH) return id;
		}
		return uint16_t { 0 };
	}();
	if (manaLeechId == 0) return;
	const Slots_t order[] = { CONST_SLOT_LEFT, CONST_SLOT_HEAD };
	for (auto slot : order) {
		auto item = player->getInventoryItem(slot);
		if (item && item->hasImbuementCategoryId(CAT_MANA_LEECH)) {
			// #515 r3: a party hunt's knight logs that the leech IS on (it is silent otherwise, and the
			// round-2 question "was it on this run?" had no answer in the journal).
			if (bot.partyHuntId != 0) {
				botlog::debug("[KNIGHT_LEECH] present bot='{}' lvl={} slot={}", bot.name, player->getLevel(),
					slot == CONST_SLOT_LEFT ? "weapon" : "head");
			}
			return; // already has it
		}
	}
	for (auto slot : order) {
		auto item = player->getInventoryItem(slot);
		if (!item || item->getImbuementSlot() == 0) continue;
		if (!item->hasImbuementType(static_cast<ImbuementTypes_t>(CAT_MANA_LEECH), 3)) continue;
		const bool equipped = item->getParent() == player;
		int8_t freeIdx = botcompat::freeImbuementSlot(item);
		std::string swapped = "-";
		if (freeIdx < 0) {
			for (uint8_t i = 0; i < item->getImbuementSlot(); ++i) {
				ImbuementInfo info;
				if (!item->getImbuementInfo(i, &info) || !info.imbuement) continue;
				const uint16_t cat = info.imbuement->getCategory();
				if (cat < 11 || cat > 14) continue; // only a melee/shield skill imbuement gives way
				swapped = info.imbuement->getName();
				if (equipped) player->removeItemImbuementStats(info.imbuement);
				item->clearImbuement(i, info.imbuement->getID());
				freeIdx = static_cast<int8_t>(i);
				break;
			}
		}
		if (freeIdx < 0) continue;
		Imbuement* imb = g_imbuements().getImbuement(manaLeechId);
		if (!imb) return;
		if (equipped) player->addItemImbuementStats(imb);
		item->setImbuement(static_cast<uint8_t>(freeIdx), manaLeechId, 0xFFFFFF);
		player->sendStats();
		botlog::debug("[KNIGHT_LEECH] bot='{}' lvl={} slot={} added=mana_leech swapped='{}'", bot.name, player->getLevel(),
			slot == CONST_SLOT_LEFT ? "weapon" : "head", swapped);
		return;
	}
}

void BotEngine::applyHuntProtections(BotState& bot, const std::shared_ptr<Player>& player, const HuntScript& script, const char* why) {
	if (!player || player->getLevel() < 50) return; // the same gate as applyBotImbuements
	ensureKnightManaLeech(bot, player);
	const auto& prof = huntProtProfile(script);
	if (!prof.ready || prof.cat1 == 0) return;

	// Tier-3 protection imbuement id per category (same discovery as applyBotImbuements).
	static const std::unordered_map<uint16_t, uint16_t> protIdByCat = [] {
		std::unordered_map<uint16_t, uint16_t> out;
		for (uint16_t id = 1; id <= 69; ++id) {
			Imbuement* imb = g_imbuements().getImbuement(id);
			if (!imb || imb->getBaseID() != 3 || !isProtCategory(imb->getCategory())) continue;
			out.try_emplace(imb->getCategory(), id);
		}
		return out;
	}();

	struct SlotWant { Slots_t slot; uint16_t want[2]; const char* name; };
	const uint16_t shieldFirst = prof.cat2Strong && prof.cat2 ? prof.cat2 : prof.cat1;
	const SlotWant plan[] = {
		{ CONST_SLOT_ARMOR, { prof.cat1, prof.cat2 }, "armor" },
		{ CONST_SLOT_RIGHT, { shieldFirst, shieldFirst == prof.cat1 ? prof.cat2 : prof.cat1 }, "shield" },
		{ CONST_SLOT_LEGS, { prof.cat1, prof.cat2 }, "legs" },
	};
	uint32_t removed = 0, added = 0;
	std::string detail;
	for (const auto& sw : plan) {
		auto item = player->getInventoryItem(sw.slot);
		if (!item) continue;
		const uint8_t slots = item->getImbuementSlot();
		if (slots == 0) continue;
		const bool equipped = item->getParent() == player;
		// 1. Drop protections this hunt does not want (crit / leech / skill imbuements stay).
		for (uint8_t i = 0; i < slots; ++i) {
			ImbuementInfo info;
			if (!item->getImbuementInfo(i, &info) || !info.imbuement) continue;
			const uint16_t cat = info.imbuement->getCategory();
			if (!isProtCategory(cat) || cat == sw.want[0] || cat == sw.want[1]) continue;
			if (equipped) player->removeItemImbuementStats(info.imbuement);
			item->clearImbuement(i, info.imbuement->getID());
			++removed;
		}
		// 2. Fill free sub-slots with the wanted protections, in order.
		for (uint16_t cat : sw.want) {
			if (cat == 0 || item->hasImbuementCategoryId(cat)) continue;
			if (!item->hasImbuementType(static_cast<ImbuementTypes_t>(cat), 3)) continue;
			const int8_t free = botcompat::freeImbuementSlot(item);
			if (free < 0) break;
			const auto idIt = protIdByCat.find(cat);
			if (idIt == protIdByCat.end()) continue;
			Imbuement* imb = g_imbuements().getImbuement(idIt->second);
			if (!imb) continue;
			if (equipped) player->addItemImbuementStats(imb);
			item->setImbuement(static_cast<uint8_t>(free), idIt->second, 0xFFFFFF);
			++added;
			detail += fmt::format("{}{}+{}", detail.empty() ? "" : " ", sw.name, kProtElemName[cat - 3]);
		}
	}
	if (removed + added > 0) {
		player->sendStats();
		botlog::debug("[HUNT_PROT] apply bot='{}' lvl={} script={} why={} removed={} added={} [{}]",
			bot.name, player->getLevel(), script.id, why, removed, added, detail);
	}
}

void BotEngine::applyHuntProtectionsForTeam(BotState& bot, const char* why) {
	const HuntScript* script = nullptr;
	for (const auto& s : huntScripts_) {
		if (s.id == bot.huntScriptId) { script = &s; break; }
	}
	if (!script) return;
	if (auto p = bot.getPlayer()) applyHuntProtections(bot, p, *script, why);
	if (!bot.isPartyHuntLeader || bot.partyHuntId == 0) return;
	const auto mIt = s_partyHuntMembers.find(bot.partyHuntId);
	if (mIt == s_partyHuntMembers.end()) return;
	for (uint32_t guid : mIt->second) {
		if (guid == bot.guid) continue;
		const auto idx = guidToIndex_.find(guid);
		if (idx == guidToIndex_.end()) continue;
		BotState& member = bots_[idx->second];
		if (!member.active) continue; // a sleeping member is re-checked at the leader's next phase start
		if (auto mp = member.getPlayer()) applyHuntProtections(member, mp, *script, why);
	}
}

// Apply level-scaled forge tier to a bot's equipped gear so Fatal/Momentum/Ruse/
// Transcendence/Amplification chance formulas return non-zero.
// Slot mapping (verified in combat.cpp:2502 + player.cpp:10378/10461/12057 + multipliers at FEET):
//   LEFT  -> Fatal (Onslaught)
//   HEAD  -> Momentum
//   ARMOR -> Ruse (Dodge)
//   LEGS  -> Transcendence
//   FEET  -> Amplification (multiplies the other four chances)
// setTier is a silent no-op on items with upgradeClassification == 0 (non-tierable), but we
// guard explicitly to keep the log line accurate.
// Map a bot level to a realistic forge tier (capped at 6 — tier 7-10 gear is
// implausible for simulated players). Bands mirror the level distribution in
// tools/bot_population_generator/generate.py LEVEL_TIERS (keep in sync):
//   level         forge tier   band intent
//   <100          0            8-100   (newbie, no forge)
//   100-249       1            100-250
//   250-374       2 \ 250-500 band -> 2-3, split at 375
//   375-499       3 /
//   500-599       3 \ 500-700 band -> 3-4, split at 600
//   600-699       4 /
//   700-799       4 \ 700-900 band -> 4-5, split at 800
//   800-899       5 /
//   900-1049      5 \ 900+ bands  -> 5-6, split at 1050
//   >=1050        6 /
// Strict `<` cutoffs throughout so exact boundary levels (100/250/500/700/900)
// land in the higher band, matching the generator's tier column.
static uint8_t botForgeTierForLevel(uint32_t lv) {
	if (lv < 100)  return 0;
	if (lv < 250)  return 1;
	if (lv < 375)  return 2;
	if (lv < 600)  return 3;  // 375-499 (2-3 band) + 500-599 (3-4 band) both -> 3
	if (lv < 800)  return 4;  // 600-699 (3-4 band) + 700-799 (4-5 band) both -> 4
	if (lv < 1050) return 5;  // 800-899 (4-5 band) + 900-1049 (5-6 band) both -> 5
	return 6;
}

void BotEngine::applyBotForgeTiers(const std::shared_ptr<Player>& player) {
	const uint32_t lv = player->getLevel();
	const uint8_t tier = botForgeTierForLevel(lv);
	if (tier == 0) return;

	static const Slots_t tierSlots[] = {
		CONST_SLOT_LEFT,
		CONST_SLOT_HEAD,
		CONST_SLOT_ARMOR,
		CONST_SLOT_LEGS,
		CONST_SLOT_FEET,
	};
	uint32_t applied = 0;
	for (auto slot : tierSlots) {
		auto item = player->getInventoryItem(slot);
		if (!item) continue;
		if (item->getClassification() == 0) continue;
		if (item->getTier() == tier) continue;
		item->setTier(tier);
		++applied;
	}
	if (applied > 0) {
		botlog::debug("[BotEngine] Applied tier {} to {} slot(s) for '{}' (lv={})",
			tier, applied, player->getName(), lv);
	}
}

std::string BotEngine::detectNearestPOI(uint32_t townId, const Position& pos) const {
	auto it = cityRouteGraphs_.find(townId);
	if (it == cityRouteGraphs_.end()) return "";

	std::string best;
	int32_t bestDist = 999;
	for (auto& [name, p] : it->second.pois) {
		int32_t d = std::abs(static_cast<int32_t>(pos.x) - static_cast<int32_t>(p.x))
			+ std::abs(static_cast<int32_t>(pos.y) - static_cast<int32_t>(p.y))
			+ std::abs(static_cast<int32_t>(pos.z) - static_cast<int32_t>(p.z)) * 10;
		if (d < bestDist) {
			bestDist = d;
			best = name;
		}
	}
	return best;
}

// Phase 8: reverse-reachability. Returns every POI that can reach `dst` within maxHops by
// chaining authored routes. Used so findBestRouteSource can pick a source whose path to the
// destination is a multi-hop CHAIN, not just a single authored pair — otherwise the auto-detect
// path (srcPOI empty, which is the common case) bails before multi-hop routing is ever consulted.
// One reverse BFS instead of a forward BFS per candidate; town graphs are tiny (~5-15 POIs).
static std::unordered_set<std::string> botPoisReachingDst(const CityRouteGraph& graph,
                                                          const std::string& dst, int maxHops) {
	std::unordered_set<std::string> reaching;
	std::vector<std::string> frontier { dst };
	for (int hop = 0; hop < maxHops && !frontier.empty(); hop++) {
		std::vector<std::string> next;
		for (const auto& srcAndDsts : graph.pairs) {
			const std::string& cand = srcAndDsts.first;
			if (reaching.count(cand) || cand == dst) {
				continue;
			}
			for (const auto& target : frontier) {
				if (srcAndDsts.second.find(target) != srcAndDsts.second.end()) {
					reaching.insert(cand);
					next.push_back(cand);
					break;
				}
			}
		}
		frontier.swap(next);
	}
	return reaching;
}

std::string BotEngine::findBestRouteSource(uint32_t townId, const Position& pos,
	const std::string& dstPOI, const std::unordered_set<std::string>& excluded) const {
	auto it = cityRouteGraphs_.find(townId);
	if (it == cityRouteGraphs_.end()) return "";

	struct Candidate { std::string name; int32_t dist; };
	std::vector<Candidate> candidates;

	for (const auto& [srcName, dstMap] : it->second.pairs) {
		if (srcName == dstPOI) continue;         // skip self-routes
		if (excluded.count(srcName)) continue;    // skip already-tried sources
		if (dstMap.find(dstPOI) == dstMap.end()) continue; // no route to destination

		auto poiIt = it->second.pois.find(srcName);
		if (poiIt == it->second.pois.end()) continue;
		int32_t d = std::abs(static_cast<int32_t>(pos.x) - static_cast<int32_t>(poiIt->second.x))
			+ std::abs(static_cast<int32_t>(pos.y) - static_cast<int32_t>(poiIt->second.y))
			+ std::abs(static_cast<int32_t>(pos.z) - static_cast<int32_t>(poiIt->second.z)) * 10;
		candidates.push_back({ srcName, d });
	}

	// BOT_NAV_REALISM Phase 8: no POI has a DIRECT authored route to the destination. Before
	// giving up (which sends the caller to a teleport fallback), retry allowing multi-hop chains:
	// accept any source that can reach dstPOI by chaining authored routes. loadCityRouteCore then
	// stitches the legs together.
	if (candidates.empty() && botNavGraphEnabledForTown(townId)) {
		const auto reaching = botPoisReachingDst(it->second, dstPOI, 3);
		for (const auto& srcName : reaching) {
			if (srcName == dstPOI || excluded.count(srcName)) continue;
			auto poiIt = it->second.pois.find(srcName);
			if (poiIt == it->second.pois.end()) continue;
			int32_t d = std::abs(static_cast<int32_t>(pos.x) - static_cast<int32_t>(poiIt->second.x))
				+ std::abs(static_cast<int32_t>(pos.y) - static_cast<int32_t>(poiIt->second.y))
				+ std::abs(static_cast<int32_t>(pos.z) - static_cast<int32_t>(poiIt->second.z)) * 10;
			candidates.push_back({ srcName, d });
		}
	}

	if (candidates.empty()) return "";
	std::sort(candidates.begin(), candidates.end(),
		[](const Candidate& a, const Candidate& b) { return a.dist < b.dist; });

	return candidates[0].name;
}

const std::vector<Waypoint>* BotEngine::findCityRoute(uint32_t townId, const std::string& src, const std::string& dst) const {
	auto it = cityRouteGraphs_.find(townId);
	if (it == cityRouteGraphs_.end()) return nullptr;

	// Direct route
	auto srcIt = it->second.pairs.find(src);
	if (srcIt != it->second.pairs.end()) {
		auto dstIt = srcIt->second.find(dst);
		if (dstIt != srcIt->second.end()) {
			return &dstIt->second;
		}
	}

	return nullptr;
}

// Player-free core. Looks up the route in cityRouteGraphs_, copies waypoints into
// bot.cityRouteWps, sets followingCityRoute. Mirrors the source-resolution and
// destination-tracking semantics of the live path; the only thing the live wrapper
// adds is castLog (which requires a Player).
// ---- BOT_NAV_REALISM Phase 8: multi-hop city routing over the existing pair data ----
// `bot_city_routes` stores POINT-TO-POINT pairs, so a bot could only walk src->dst when that exact
// pair had been authored; every other request fell through to a teleport fallback. This treats the
// stored pairs as EDGES of a per-town graph and BFS-searches for a chain (src -> X -> dst),
// concatenating the legs — the playerbots TravelNode idea applied to data we already own, with no
// new schema and no offline builder. Legs join exactly at the shared POI tile, so the concatenation
// is geometrically continuous and each leg is already a validated, walkable route.
static bool botNavGraphEnabledForTown(uint32_t townId) {
	const std::string cfg = g_configManager().getString(BOT_NAV_GRAPH_TOWNS);
	if (cfg.empty()) {
		return false;
	}
	if (cfg == "all") {
		return true;
	}
	// csv of town ids
	const std::string needle = std::to_string(townId);
	size_t pos = 0;
	while (pos < cfg.size()) {
		size_t comma = cfg.find(',', pos);
		std::string tok = cfg.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
		// trim spaces
		while (!tok.empty() && tok.front() == ' ') tok.erase(tok.begin());
		while (!tok.empty() && tok.back() == ' ') tok.pop_back();
		if (tok == needle) {
			return true;
		}
		if (comma == std::string::npos) break;
		pos = comma + 1;
	}
	return false;
}

// BOT_NAV_REALISM Phase 9 (junction branching): `botSeed` randomises the order in which each
// node's neighbours are expanded. BFS still returns a SHORTEST chain, but when several chains tie
// on hop count, different bots discover different ones — so bots heading to the same destination
// don't all funnel through the same intermediate POI. This is the city half of "junction
// branching": equal-cost alternatives sampled per bot, rather than a fixed map iteration order.
static bool findCityRouteMultiHop(const CityRouteGraph& graph, const std::string& src,
                                  const std::string& dst, std::vector<Waypoint>& out,
                                  int maxHops, size_t maxWaypoints, int& hopsOut,
                                  uint32_t botSeed = 0, std::vector<std::string>* chainOut = nullptr) {
	if (src.empty() || dst.empty() || src == dst) {
		return false;
	}
	if (graph.pairs.find(src) == graph.pairs.end()) {
		return false;
	}
	// BFS over POI names (edges are authored routes). Shortest hop-count wins, which keeps the
	// concatenated walk as short as the data allows.
	std::unordered_map<std::string, std::string> prev;
	std::unordered_map<std::string, int> depth;
	std::vector<std::string> queue;
	size_t head = 0;
	queue.push_back(src);
	depth[src] = 0;
	bool found = false;
	while (head < queue.size() && !found) {
		const std::string cur = queue[head++];
		const int curDepth = depth[cur];
		if (curDepth >= maxHops) {
			continue;
		}
		auto it = graph.pairs.find(cur);
		if (it == graph.pairs.end()) {
			continue;
		}
		// Phase 9: expand neighbours in a per-bot order so tied-length chains differ per bot.
		std::vector<const std::string*> neighbours;
		neighbours.reserve(it->second.size());
		for (const auto& nextPair : it->second) {
			neighbours.push_back(&nextPair.first);
		}
		if (botSeed != 0 && neighbours.size() > 1) {
			// Deterministic per-bot shuffle (same bot always resolves a tie the same way, so its
			// route is stable across ticks; different bots diverge).
			uint32_t h = botSeed ^ static_cast<uint32_t>(curDepth * 0x9E3779B1u);
			for (size_t i = neighbours.size(); i > 1; i--) {
				h ^= h << 13; h ^= h >> 17; h ^= h << 5; // xorshift32
				std::swap(neighbours[i - 1], neighbours[h % i]);
			}
		}
		for (const std::string* nextPtr : neighbours) {
			const std::string& next = *nextPtr;
			if (depth.find(next) != depth.end()) {
				continue; // already reached at an equal-or-shorter depth
			}
			depth[next] = curDepth + 1;
			prev[next] = cur;
			if (next == dst) {
				found = true;
				break;
			}
			queue.push_back(next);
		}
	}
	if (!found) {
		return false;
	}
	// Rebuild the POI chain dst <- ... <- src.
	std::vector<std::string> chain;
	for (std::string n = dst;;) {
		chain.push_back(n);
		auto p = prev.find(n);
		if (p == prev.end()) {
			break;
		}
		n = p->second;
	}
	std::reverse(chain.begin(), chain.end());
	if (chain.size() < 3) {
		return false; // that's a direct pair — the caller already tried it
	}
	out.clear();
	for (size_t i = 0; i + 1 < chain.size(); i++) {
		auto legIt = graph.pairs.find(chain[i]);
		if (legIt == graph.pairs.end()) {
			return false;
		}
		auto wpIt = legIt->second.find(chain[i + 1]);
		if (wpIt == legIt->second.end()) {
			return false;
		}
		for (const auto& w : wpIt->second) {
			out.push_back(w);
			if (out.size() > maxWaypoints) {
				return false; // absurdly long chain — let the caller fall back
			}
		}
	}
	hopsOut = static_cast<int>(chain.size()) - 1;
	if (chainOut) {
		*chainOut = chain;
	}
	return !out.empty();
}


// Resolve src -> dst exactly as loadCityRouteCore does: the authored direct pair first, then the
// multi-hop chain fallback. Factored out so the `/cavebot splice` audit sees the SAME waypoint list
// the runtime will act on rather than an approximation of it — a diagnostic that models the walker
// only approximately is how `/cavebot route`'s parity traps got written in the first place.
//
// Returns a pointer to the graph's own vector for a direct pair, or to `scratch` for a chain, or
// nullptr if neither exists. `chainKey` receives "src>dst" or "src>mid>dst": the identity of the
// resolved route, which the splice cache keys on. It must include the whole chain because
// findCityRouteMultiHop shuffles neighbour expansion per botSeed, so two bots can legitimately
// resolve the same src->dst to different chains.
const std::vector<Waypoint>* BotEngine::resolveCityRoute(uint32_t townId, const std::string& src,
                                                         const std::string& dst,
                                                         std::vector<Waypoint>& scratch,
                                                         std::string& chainKey,
                                                         uint32_t botSeed) const {
	chainKey.clear();
	if (const auto* direct = findCityRoute(townId, src, dst)) {
		chainKey = fmt::format("{}>{}", src, dst);
		return direct;
	}
	if (!botNavGraphEnabledForTown(townId)) {
		return nullptr;
	}
	auto graphIt = cityRouteGraphs_.find(townId);
	if (graphIt == cityRouteGraphs_.end()) {
		return nullptr;
	}
	int hops = 0;
	std::vector<std::string> chain;
	if (!findCityRouteMultiHop(graphIt->second, src, dst, scratch, 3, 400, hops, botSeed, &chain)) {
		return nullptr;
	}
	for (const auto& poi : chain) {
		if (!chainKey.empty()) {
			chainKey += ">";
		}
		chainKey += poi;
	}
	return &scratch;
}


// BOT_ROUTE_SPLICE. Return the detour-spliced version of `original`, or `original` itself when the
// route has nothing to splice. Never mutates the graph's own vector — that is load-bearing: the
// `/cavebot csv` dump reads cityRouteGraphs_ directly, and the authored-CSV migration's parity gate
// is byte-identical output. The spliced copy lives here instead.
//
// `key` is the route's IDENTITY, "src>dst" for an authored pair or "src>mid>dst" for a chain. The
// chain has to be in there: findCityRouteMultiHop shuffles neighbour expansion per botSeed, so two
// bots can legitimately resolve the same src->dst to different chains with different splices.
//
// Two maps, not one. A miss in `routeSpliceCache_` is ambiguous on its own — it means either "no
// splice" or "not evaluated yet" — and for lazily-evaluated chains those differ. `routeSpliceClean_`
// records "evaluated, nothing to do", so an unspliceable chain pays its gates once rather than on
// every route start.
const std::vector<Waypoint>* BotEngine::spliceRouteCached(uint32_t townId, const std::string& key,
                                                          const std::vector<Waypoint>& original) {
	const std::string full = fmt::format("{}|{}", townId, key);
	auto hit = routeSpliceCache_.find(full);
	if (hit != routeSpliceCache_.end()) {
		return &hit->second;
	}
	if (routeSpliceClean_.count(full)) {
		return &original;
	}
	std::vector<Waypoint> copy = original;
	std::vector<std::string> log;
	const size_t cut = spliceRouteDetours(copy, full, &log);
	if (cut == 0) {
		routeSpliceClean_.insert(full);
		return &original;
	}
	s_routeSpliceRoutes++;
	s_routeSpliceWpsSaved += static_cast<uint32_t>(cut);
	for (const auto& line : log) {
		botlog::debug("[SPLICE] {}", line);
	}
	auto ins = routeSpliceCache_.emplace(full, std::move(copy));
	return &ins.first->second;
}

// Precompute every authored direct pair at load, so the runtime never pays a gate on a tick and the
// journal carries one auditable inventory per boot. Runs in reloadBotData's derived-builder step,
// beside buildZPortalGraph — which sweeps the map in the same function, so the map is provably
// loaded here.
//
// Chains are deliberately NOT precomputed: they are per-bot randomised and cannot be enumerated.
// They splice lazily through the same spliceRouteCached and land in the same two maps.

// ============================================================================
// BOT_TRAVEL_ARRIVE_MIX — where a bot goes when it lands in a destination town.
//
// Before this, every arrival walked to the depot; the temple was reached only when no depot route
// resolved, and shops never at all. Bots did reach temples and shops eventually, but as a LATER
// idle reroll, so the moment of stepping off the boat always looked identical.
// ============================================================================

namespace {

// The shop-class route endpoints, as they are actually spelled in the authored data.
// `trainer` (singular) is NOT a typo to be normalised away — Yalahar authors it that way
// (`yalahar|depot~trainer:`) while every other town uses `trainers`. Both are the same kind of
// place, so both belong in this set; leaving the singular out would have quietly filed Yalahar's
// trainers under "other".
const std::unordered_set<std::string>& botArriveShopNames() {
	static const std::unordered_set<std::string> names = {
		"ammo", "bank", "food", "loot", "potions", "runes", "tools", "trainer", "trainers",
	};
	return names;
}

bool botArriveIsShop(const std::string& poi) {
	if (botArriveShopNames().count(poi)) {
		return true;
	}
	// The loot traders are authored per-NPC: loot.yanni, loot.oiriz, loot.habdel, loot.azil,
	// loot.morpel, loot.romella.
	return poi.rfind("loot.", 0) == 0;
}

// Endpoints that are neither shops nor somewhere we want to send a landing bot.
bool botArriveIsExcluded(const std::string& poi) {
	if (poi.empty()) {
		return true;
	}
	// Core arrival/egress POIs are handled by their own buckets, or are where the bot already is.
	if (poi == "depot" || poi == "temple" || poi == "boat" || poi == "carpet") {
		return true;
	}
	// `depot.2` (Venore) is a second depot. It is a perfectly good place, but filing it under
	// "other" would let an "other" roll produce a depot arrival and blur the measured split.
	if (poi.rfind("depot", 0) == 0) {
		return true;
	}
	// `exit-potions` (Edron) is a route EGRESS marker, not a destination anyone travels to.
	if (poi.rfind("exit-", 0) == 0) {
		return true;
	}
	// Defensive: the loader skips malformed `town|n:` rows before they ever become endpoints
	// (bot_data.cpp, the "is not 'town|src~dst:'" branch), so this matches nothing today. Kept
	// because the cost is one scan and the failure it prevents is a bot routed to a non-place.
	return poi.find('|') != std::string::npos || poi.find(' ') != std::string::npos;
}

} // namespace

// Build, per town, the set of POIs a landing bot could be sent to. BFS from the arrival POIs
// (`boat`, `carpet`) over the authored pair graph to depth 3 — the SAME bound
// findCityRouteMultiHop applies from loadCityRouteCore, so this index can never promise a target
// the router will then refuse to deliver.
void BotEngine::buildTravelArriveTargets() {
	travelArriveTargets_.clear();
	size_t townsWithShops = 0;
	size_t townsWithOthers = 0;
	for (const auto& [townId, graph] : cityRouteGraphs_) {
		std::unordered_set<std::string> seen;
		std::vector<std::string> frontier;
		for (const char* arrival : { "boat", "carpet" }) {
			if (graph.pairs.count(arrival)) {
				seen.insert(arrival);
				frontier.emplace_back(arrival);
			}
		}
		for (int hop = 0; hop < 3 && !frontier.empty(); hop++) {
			std::vector<std::string> next;
			for (const auto& node : frontier) {
				auto it = graph.pairs.find(node);
				if (it == graph.pairs.end()) {
					continue;
				}
				for (const auto& [dst, wps] : it->second) {
					if (seen.insert(dst).second) {
						next.push_back(dst);
					}
				}
			}
			frontier.swap(next);
		}
		TravelArriveTargets t;
		for (const auto& poi : seen) {
			if (botArriveIsExcluded(poi)) {
				continue;
			}
			if (botArriveIsShop(poi)) {
				t.shops.push_back(poi);
			} else {
				t.others.push_back(poi);
			}
		}
		// Deterministic order so a given config produces a reproducible split across restarts;
		// the per-arrival pick is random, the list is not.
		std::sort(t.shops.begin(), t.shops.end());
		std::sort(t.others.begin(), t.others.end());
		if (!t.shops.empty()) {
			townsWithShops++;
		}
		if (!t.others.empty()) {
			townsWithOthers++;
		}
		travelArriveTargets_[townId] = std::move(t);
	}
	botlog::debug("[ARRIVE] travel arrival index: {} town(s), {} with shops, {} with other POIs",
		travelArriveTargets_.size(), townsWithShops, townsWithOthers);
}

// Roll where this journey should end. Returns a concrete POI name; never empty.
//
// Weight walk rather than four independent percentage gates. That matches how TABLE A and TABLE B
// are consumed elsewhere in this engine, and it means an operator who edits one number without
// rebalancing the others gets a proportionally shifted split instead of a silent cliff.
// Bump the realised-split counter for a resolved arrival. Classifying here rather than at the
// two call sites keeps the live handler and the virtual twin counting the same way.
void BotEngine::noteTravelArrivalClass(const std::string& poi) {
	if (poi == "depot") {
		s_arriveDepotCount++;
	} else if (poi == "temple") {
		s_arriveTempleCount++;
	} else if (botArriveIsShop(poi)) {
		s_arriveShopCount++;
	} else {
		s_arriveOtherCount++;
	}
}

std::string BotEngine::pickTravelArrivalTarget(const BotState& bot, uint32_t destTownId) const {
	// HUNT-BOUND: forced to the depot. Arrival hands straight to HuntPhase::PREPARING, whose first
	// act is a depot route and whose third is depot->potions. Rolling a shop here would walk the
	// bot across town only to walk it back, which reads as a bug, not as realism — and the
	// "restock before hunting" behaviour this feature might seem to add already exists inside
	// PREPARING.
	if (bot.pendingHuntAfterTravel) {
		return "depot";
	}
	// PARTY ASSEMBLY: same reasoning, different clock. A member travelling to an assembly anchor
	// holds everyone else at the barrier until it arrives, and arrival is only recognised once the
	// arrival route completes. A rolled shop lengthens assembly for the whole party.
	if (s_rvMember.count(bot.guid)) {
		return "depot";
	}

	auto& cm = g_configManager();
	const int32_t wDepot = std::max<int32_t>(0, static_cast<int32_t>(cm.getNumber(BOT_TRAVEL_ARRIVE_DEPOT_PCT)));
	const int32_t wTemple = std::max<int32_t>(0, static_cast<int32_t>(cm.getNumber(BOT_TRAVEL_ARRIVE_TEMPLE_PCT)));
	const int32_t wShop = std::max<int32_t>(0, static_cast<int32_t>(cm.getNumber(BOT_TRAVEL_ARRIVE_SHOP_PCT)));
	const int32_t wOther = std::max<int32_t>(0, static_cast<int32_t>(cm.getNumber(BOT_TRAVEL_ARRIVE_OTHER_PCT)));
	const int32_t total = wDepot + wTemple + wShop + wOther;
	if (total <= 0) {
		return "depot"; // all weights zeroed — uniform_random(1,0) is UB, and depot is the safe pick
	}

	auto idx = travelArriveTargets_.find(destTownId);
	const TravelArriveTargets* targets = (idx != travelArriveTargets_.end()) ? &idx->second : nullptr;

	int32_t roll = uniform_random(1, total);
	if ((roll -= wDepot) <= 0) {
		return "depot";
	}
	if ((roll -= wTemple) <= 0) {
		return "temple";
	}
	if ((roll -= wShop) <= 0) {
		if (targets && !targets->shops.empty()) {
			return targets->shops[uniform_random(0, static_cast<int32_t>(targets->shops.size()) - 1)];
		}
		return "depot"; // no shop authored in this town — 9 of 18 are like this
	}
	if (targets && !targets->others.empty()) {
		return targets->others[uniform_random(0, static_cast<int32_t>(targets->others.size()) - 1)];
	}
	return "depot";
}

void BotEngine::spliceCityRoutesAtLoad() {
	const int64_t start = OTSYS_TIME();
	size_t routes = 0;
	for (const auto& [townId, graph] : cityRouteGraphs_) {
		for (const auto& [src, dstMap] : graph.pairs) {
			for (const auto& [dst, wps] : dstMap) {
				routes++;
				spliceRouteCached(townId, fmt::format("{}>{}", src, dst), wps);
			}
		}
	}
	botlog::debug("[SPLICE] precomputed {} authored route(s) in {}ms — {} spliced, {} waypoint(s) "
		"removed, {} left unchanged",
		routes, OTSYS_TIME() - start, s_routeSpliceRoutes, s_routeSpliceWpsSaved,
		routeSpliceClean_.size());
}

bool BotEngine::loadCityRouteCore(BotState& bot, const std::string& srcPOI, const std::string& dstPOI) {
	// Clear tried sources if destination changed
	if (bot.lastRouteDestination != dstPOI) {
		bot.triedRouteSources.clear();
		bot.lastRouteDestination = dstPOI;
	}

	// Determine source: explicit or smart auto-detect (finds closest untried POI with a route to dstPOI)
	std::string src = srcPOI.empty()
		? findBestRouteSource(bot.townId, bot.currentPos, dstPOI, bot.triedRouteSources)
		: srcPOI;
	if (src.empty() || src == dstPOI) return false;

	const auto* route = findCityRoute(bot.townId, src, dstPOI);

	// BOT_NAV_REALISM Phase 8: no direct pair authored — try a multi-hop chain through the pair
	// graph (src -> X -> dst) before giving up and letting the caller teleport. `multiHop` is a
	// local, but its contents are copied into bot.cityRouteWps immediately below.
	std::vector<Waypoint> multiHop;
	// BOT_ROUTE_SPLICE: the route's identity, "src>dst" for an authored pair, "src>mid>dst" for a
	// chain. The splice cache keys on it and the chain must be in there — tie-breaks are shuffled
	// per bot, so two bots can resolve the same src->dst to different chains.
	std::string spliceKey = fmt::format("{}>{}", src, dstPOI);
	if (!route && botNavGraphEnabledForTown(bot.townId)) {
		auto graphIt = cityRouteGraphs_.find(bot.townId);
		if (graphIt != cityRouteGraphs_.end()) {
			int hops = 0;
			std::vector<std::string> chain;
			// Phase 9: pass the bot's nav seed so equal-length chains are sampled per bot.
			if (findCityRouteMultiHop(graphIt->second, src, dstPOI, multiHop, 3, 400, hops,
					botNavSeed(bot.guid), &chain)) {
				spliceKey.clear();
				for (const auto& poi : chain) {
					if (!spliceKey.empty()) {
						spliceKey += ">";
					}
					spliceKey += poi;
				}
				s_graphMultiHopCount++;
				s_graphHopSum += static_cast<uint32_t>(hops);
				castLog(bot, fmt::format("ROUTE: multi-hop {} -> {} via {} legs ({} waypoints)",
					src, dstPOI, hops, multiHop.size()));
				route = &multiHop;
			}
		}
	}
	if (!route) return false;

	// BOT_ROUTE_SPLICE. Authored city routes are frequently a naive concatenation of two legs
	// through the temple -- farmine|carpet~depot IS carpet~temple + temple~depot -- so the bot
	// walks down into the temple and straight back out mid-journey. Substitute the spliced list,
	// which is precomputed for authored pairs and computed once on first use for chains. Returns
	// `route` unchanged when there is nothing to splice, which is the common case.
	route = spliceRouteCached(bot.townId, spliceKey, *route);

	bot.cityRouteWps = *route;
	bot.cityRouteIdx = 0;
	bot.followingCityRoute = true;
	s_lastRouteSource[bot.guid] = src;
	s_routeWpTimer.erase(bot.guid);
	s_routeProgress.erase(bot.guid);
	return true;
}

bool BotEngine::startCityRoute(BotState& bot, const std::string& srcPOI, const std::string& dstPOI) {
	if (!loadCityRouteCore(bot, srcPOI, dstPOI)) return false;
	// New route entry — refill the safeTeleportLanding rewind allowance.
	resetTpRewindBudget(bot.guid);
	castLog(bot, fmt::format("ROUTE: {} -> {} ({} waypoints)",
		s_lastRouteSource[bot.guid], dstPOI, bot.cityRouteWps.size()));
	// #229: live only (the virtual twin loads through loadCityRouteCore and never gets here).
	if (auto rit = s_routeResumeAfterWake.find(bot.guid); rit != s_routeResumeAfterWake.end()) {
		const bool fresh = OTSYS_TIME() - rit->second < 60000;
		s_routeResumeAfterWake.erase(rit);
		if (fresh) {
			resumeCityRouteAfterWake(bot);
		}
	}
	return true;
}

void BotEngine::resumeCityRouteAfterWake(BotState& bot) {
	const auto& wps = bot.cityRouteWps;
	if (wps.empty()) {
		return;
	}
	const Position at = bot.currentPos;
	auto cheb = [&](const Position& p) {
		return std::max(std::abs(static_cast<int32_t>(p.x) - static_cast<int32_t>(at.x)),
			std::abs(static_cast<int32_t>(p.y) - static_cast<int32_t>(at.y)));
	};
	if (wps.front().pos.z == at.z && cheb(wps.front().pos) <= 3) {
		return; // at the start already: the ordinary case
	}
	// Distance alone is the bug: both lanes of a U are within a few tiles. The step field is the
	// walker's own reach from here (same rules and cache as the planner's floods), so a waypoint
	// behind the wall reads unreachable or far, however close it looks.
	const ZStepPtr field = zWalkStepsFrom(at);
	if (!field) {
		return;
	}
	// #299: a waypoint that acts on the world (a lift lever, a door, a gate, an NPC, a teleport) is never
	// resumed PAST on a tie. Kazordoon's depot~boat is stand(A), use_with lever, stand(A), then z15: a bot
	// woken on A tied wp1 and wp3, took wp3, skipped the lever and walked the nine floors down to the
	// boat by planner hops (Di Flamewhisper, #288's window). A strictly nearer later waypoint still wins:
	// that bot is past the action already.
	auto actsBetween = [&](size_t from, size_t to) {
		// From the current best ITSELF: a tie never moves the cursor past an action it already points at.
		for (size_t k = from; k < to; ++k) {
			const WaypointType t = wps[k].type;
			if (t == WaypointType::USE_WITH || t == WaypointType::DOOR || t == WaypointType::ACTION
			    || t == WaypointType::MACHETE || t == WaypointType::NPC_INTERACT || t == WaypointType::TELEPORT) {
				return true;
			}
		}
		return false;
	};
	int32_t best = -1;
	size_t bestIdx = 0;
	for (size_t i = 0; i < wps.size(); ++i) {
		if (wps[i].pos.z != at.z) {
			continue;
		}
		const int32_t st = field->stepsTo(wps[i].pos);
		// `<=`: of equally near waypoints take the later one (further along the journey) -- unless an
		// action waypoint lies between them.
		if (st >= 0 && (best < 0 || st < best || (st == best && !actsBetween(bestIdx, i)))) {
			best = st;
			bestIdx = i;
		}
	}
	if (best < 0 || bestIdx == 0) {
		botlog::debug("[ROUTE_RESUME] {} town={} {}>{} wp 1/{} kept ({} to wp1, {})", bot.name, bot.townId,
			s_lastRouteSource[bot.guid], bot.lastRouteDestination, wps.size(), cheb(wps.front().pos),
			best < 0 ? "no waypoint on this floor walkable from here" : "wp1 is the nearest by walk");
		return;
	}
	bot.cityRouteIdx = bestIdx;
	s_routeWpTimer.erase(bot.guid);
	botlog::debug("[ROUTE_RESUME] {} town={} {}>{} resumed at wp {}/{} ({} walk steps; wp1 was {} tiles away)",
		bot.name, bot.townId, s_lastRouteSource[bot.guid], bot.lastRouteDestination, bestIdx + 1, wps.size(), best,
		cheb(wps.front().pos));
}

// ============================================================================
// Static data — POIs, city walk Z, boat positions, doors, spells
// ============================================================================

const std::unordered_map<uint32_t, std::vector<BotPOI>>& BotEngine::getCityPOIs() {
	return cityPOIs_;
}

const std::unordered_map<uint32_t, uint8_t>& BotEngine::getCityWalkZ() {
	static const std::unordered_map<uint32_t, uint8_t> walkZ = {
		{5, 7}, {6, 7}, {7, 11}, {8, 7}, {9, 7}, {10, 7}, {11, 8}, {12, 10},
		{13, 7}, {14, 7}, {15, 7}, {16, 7}, {17, 7}, {18, 9}, {19, 8}, {20, 6},
		{21, 6}, {22, 5}, {24, 7}, {25, 7}, {26, 7}, {27, 14}, {28, 7}, {29, 7},
		{30, 7}, {31, 5},
	};
	return walkZ;
}

// Random travel destination graph — which cities each town's boat connects to
const std::unordered_map<uint32_t, std::vector<uint32_t>>& BotEngine::getTravelDestinations() {
	// Returns the cache built once at the end of loadTravelPositions(). Each town can
	// travel directly to every other town that has a valid boat→depot or carpet→depot
	// city route (validated at build time). The legacy hardcoded neighbor allowlist
	// (Roshamuul → {Rathleton} only, etc.) is gone — bots virtualize transit, so any
	// (src, dest) pair is allowed as long as the destination has a walk_from_boat route.
	// O(1) lookup, same call-site semantics as before.
	return travelDestinationsCache_;
}

// ============================================================================
// Door table (generated from data/libs/tables/doors.lua) and what a BOT can do with each door.
// ============================================================================
//
// #341: every door here is something the server's own door actions will open for a bot, with
// two conditions, and the nav layers now agree with that instead of treating key doors as walls:
//   - KEY (locked and closed) and CUSTOM: always. key_door.lua's isBotPlayer() bypass opens a
//     locked key door without a key (verified live on 1268's 7033, #338). The old
//     isKeyLockedDoorId() wall predated that bypass and made the bitmap, the portal-graph
//     components and the navdump (hence botnavsim) treat 653 door cells as walls.
//   - QUEST: when the door carries an action id (quest_door.lua refuses aid 0 for everybody; for a
//     bot any aid passes, and closing_door.lua's step-in reads a bot's unset storage as set).
//   - LEVEL: when the door carries an action id AND the bot's level is at least aid - 1000.
//     level_door.lua's onUse lets a bot open it, but closing_door.lua's step-in has no bypass and
//     pushes an under-level bot back off the door tile, so the level requirement holds.
// House doors are not in this table's business: the house guard of the door BFS and
// Door::canUse (actions.cpp) keep bots out of houses that are not theirs.
//
// The STATIC layers (flood bitmap, components, oracle, step tables, the world navdump) are the
// view of a bot that passes every gate: any door here is passable. The level and quest-aid gates
// are per bot and per door instance, so they live where the live tile and the bot are both known:
// zFindDoorsOnPathImpl (plannerLegDoors, zFindDoorsOnPath) refuses a door doorAdmitsBot() rejects.
namespace {
	constexpr auto KL = BotDoorKind::KEY_LOCKED;
	constexpr auto KC = BotDoorKind::KEY;
	constexpr auto CU = BotDoorKind::CUSTOM;
	constexpr auto QU = BotDoorKind::QUEST;
	constexpr auto LV = BotDoorKind::LEVEL;
	struct BotDoorRow {
		uint16_t closedId;
		uint16_t openId;
		BotDoorKind kind;
	};
	// closed (or locked) id, open id, kind
	constexpr BotDoorRow kBotDoorRows[] = {
	// KeyDoorTable — locked doors (lockedDoor -> openDoor)
	{1628, 1630, KL}, {1631, 1633, KL}, {1650, 1652, KL}, {1653, 1655, KL},
	{1668, 1670, KL}, {1671, 1673, KL}, {1682, 1684, KL}, {1691, 1693, KL},
	{4912, 4911, KL}, {4913, 4914, KL}, {5097, 5099, KL}, {5106, 5108, KL},
	{5115, 5117, KL}, {5124, 5126, KL}, {5133, 5135, KL}, {5136, 5138, KL},
	{5139, 5141, KL}, {5142, 5144, KL}, {5277, 5279, KL}, {5280, 5282, KL},
	{5732, 5734, KL}, {5735, 5737, KL}, {6191, 6193, KL}, {6194, 6196, KL},
	{6248, 6250, KL}, {6251, 6253, KL}, {6799, 6796, KL}, {6801, 6798, KL},
	{6891, 6893, KL}, {6900, 6902, KL}, {7033, 7035, KL}, {7042, 7044, KL},
	{7711, 7713, KL}, {7714, 7716, KL}, {8249, 8251, KL}, {8252, 8254, KL},
	{8351, 8353, KL}, {8354, 8356, KL}, {9351, 9353, KL}, {9354, 9356, KL},
	{9551, 9553, KL}, {9560, 9562, KL}, {9858, 9860, KL}, {9867, 9869, KL},
	{11136, 11138, KL}, {11143, 11145, KL}, {11232, 11234, KL}, {11241, 11243, KL},
	{13135, 13137, KL}, {17560, 17562, KL}, {17569, 17571, KL}, {17700, 17702, KL},
	{17709, 17711, KL}, {17993, 17995, KL}, {18002, 18004, KL}, {20444, 20445, KL},
	{20453, 20454, KL}, {23873, 23877, KL}, {23875, 23878, KL}, {28364, 28368, KL},
	{28366, 28369, KL}, {30772, 30776, KL}, {30774, 30777, KL}, {37982, 37985, KL},
	{37984, 37986, KL}, {44914, 44917, KL}, {44916, 44918, KL},
	// KeyDoorTable — closed doors (closedDoor -> openDoor)
	{1629, 1630, KC}, {1632, 1633, KC}, {1651, 1652, KC}, {1654, 1655, KC},
	{1669, 1670, KC}, {1672, 1673, KC}, {1683, 1684, KC}, {1692, 1693, KC},
	{5007, 4911, KC}, {5006, 4914, KC}, {5098, 5099, KC}, {5107, 5108, KC},
	{5116, 5117, KC}, {5125, 5126, KC}, {5134, 5135, KC}, {5137, 5138, KC},
	{5140, 5141, KC}, {5143, 5144, KC}, {5278, 5279, KC}, {5281, 5282, KC},
	{5733, 5734, KC}, {5736, 5737, KC}, {6192, 6193, KC}, {6195, 6196, KC},
	{6249, 6250, KC}, {6252, 6253, KC}, {6795, 6796, KC}, {6797, 6798, KC},
	{6892, 6893, KC}, {6901, 6902, KC}, {7034, 7035, KC}, {7043, 7044, KC},
	{7712, 7713, KC}, {7715, 7716, KC}, {8250, 8251, KC}, {8253, 8254, KC},
	{8352, 8353, KC}, {8355, 8356, KC}, {9352, 9353, KC}, {9355, 9356, KC},
	{9552, 9553, KC}, {9561, 9562, KC}, {9859, 9860, KC}, {9868, 9869, KC},
	{11137, 11138, KC}, {11144, 11145, KC}, {11233, 11234, KC}, {11242, 11243, KC},
	{13136, 13137, KC}, {17561, 17562, KC}, {17570, 17571, KC}, {17701, 17702, KC},
	{17710, 17711, KC}, {17994, 17995, KC}, {18003, 18004, KC}, {20443, 20445, KC},
	{20452, 20454, KC}, {23874, 23877, KC}, {23876, 23878, KC}, {28365, 28368, KC},
	{28367, 28369, KC}, {30773, 30776, KC}, {30775, 30777, KC}, {37981, 37985, KC},
	{37983, 37986, KC}, {44913, 44917, KC}, {44915, 44918, KC},
	// CustomDoorTable (closedDoor -> openDoor)
	{1638, 1639, CU}, {1640, 1641, CU}, {1656, 1657, CU}, {1658, 1659, CU},
	{1685, 1686, CU}, {1694, 1695, CU}, {2177, 2178, CU}, {2179, 2180, CU},
	{5082, 5083, CU}, {5084, 5085, CU}, {5100, 5101, CU}, {5109, 5110, CU},
	{5118, 5119, CU}, {5127, 5128, CU}, {5283, 5284, CU}, {5285, 5286, CU},
	{5514, 5515, CU}, {5516, 5517, CU}, {6197, 6198, CU}, {6199, 6200, CU},
	{6254, 6255, CU}, {6256, 6257, CU}, {6894, 6895, CU}, {6903, 6904, CU},
	{7036, 7037, CU}, {7045, 7046, CU}, {7054, 7055, CU}, {7056, 7057, CU},
	{7717, 7718, CU}, {7719, 7720, CU}, {8255, 8256, CU}, {8257, 8258, CU},
	{8357, 8358, CU}, {8359, 8360, CU}, {9357, 9358, CU}, {9359, 9360, CU},
	{9554, 9555, CU}, {9563, 9564, CU}, {11705, 11708, CU}, {11714, 11716, CU},
	{12035, 12036, CU}, {12249, 12250, CU}, {15687, 15688, CU}, {17563, 17564, CU},
	{17572, 17573, CU}, {17703, 17704, CU}, {17712, 17713, CU}, {17996, 17997, CU},
	{18005, 18006, CU}, {18025, 18026, CU}, {20446, 20447, CU}, {20455, 20456, CU},
	{24541, 24542, CU}, {24543, 24544, CU}, {24903, 28520, CU},
	{30833, 30837, CU}, {30834, 30837, CU}, {30835, 30838, CU}, {30836, 30838, CU},
	{30849, 30853, CU}, {30850, 30854, CU}, {30851, 30855, CU}, {30852, 30856, CU},
	{31494, 31496, CU}, {31495, 31497, CU}, {31663, 31664, CU}, {31665, 31666, CU},
	{33271, 33272, CU}, {33273, 33274, CU}, {33633, 33636, CU}, {33635, 33637, CU},
	{34221, 34222, CU}, {34223, 34224, CU}, {15890, 15891, CU}, {15892, 15893, CU},
	{22502, 22503, CU}, {22504, 22505, CU}, {39660, 39666, CU}, {39661, 39667, CU},
	{48495, 48497, CU}, {48496, 48498, CU}, {48499, 48501, CU}, {48500, 48502, CU},
	{48520, 48524, CU}, {48522, 48526, CU}, {48528, 48530, CU}, {48529, 48531, CU},
	{49678, 49682, CU}, {49679, 49682, CU}, {49680, 49683, CU}, {49681, 49683, CU},
	{49684, 49688, CU}, {49685, 49688, CU}, {49686, 49689, CU}, {49687, 49689, CU},
	// QuestDoorTable (closedDoor -> openDoor)
	{1642, 1643, QU}, {1644, 1645, QU}, {1660, 1661, QU}, {1662, 1663, QU},
	{1674, 1675, QU}, {1676, 1677, QU}, {1689, 1690, QU}, {1698, 1699, QU},
	{5104, 5105, QU}, {5113, 5114, QU}, {5122, 5123, QU}, {5131, 5132, QU},
	{5287, 5288, QU}, {5289, 5290, QU}, {5749, 5748, QU}, {6201, 6202, QU},
	{6203, 6204, QU}, {6258, 6259, QU}, {6260, 6261, QU}, {6898, 6899, QU},
	{6907, 6908, QU}, {7040, 7041, QU}, {7049, 7050, QU}, {7721, 7722, QU},
	{7723, 7724, QU}, {8259, 8260, QU}, {8261, 8262, QU}, {8361, 8362, QU},
	{8363, 8364, QU}, {9361, 9362, QU}, {9363, 9364, QU}, {9558, 9559, QU},
	{9567, 9568, QU}, {9865, 9866, QU}, {9874, 9875, QU}, {11148, 11149, QU},
	{11239, 11240, QU}, {11248, 11249, QU}, {17567, 17568, QU}, {17576, 17577, QU},
	{17707, 17708, QU}, {17716, 17717, QU}, {18000, 18001, QU}, {18009, 18010, QU},
	{20450, 20451, QU}, {20459, 20460, QU}, {22506, 22507, QU}, {22508, 22509, QU},
	{28658, 28885, QU}, {28659, 28886, QU}, {30041, 30042, QU}, {30043, 30044, QU},
	{30045, 30046, QU}, {30047, 30048, QU}, {31568, 31569, QU}, {31570, 31571, QU},
	{36547, 36548, QU}, {39351, 39353, QU}, {39352, 39354, QU}, {42744, 42745, QU},
	// LevelDoorTable (closedDoor -> openDoor)
	{1646, 1647, LV}, {1648, 1649, LV}, {1664, 1665, LV}, {1666, 1667, LV},
	{1678, 1679, LV}, {1680, 1681, LV}, {1687, 1688, LV}, {1696, 1697, LV},
	{5102, 5103, LV}, {5111, 5112, LV}, {5120, 5121, LV}, {5129, 5130, LV},
	{5291, 5292, LV}, {5293, 5294, LV}, {6205, 6206, LV}, {6207, 6208, LV},
	{6262, 6263, LV}, {6264, 6265, LV}, {6896, 6897, LV}, {6905, 6906, LV},
	{7038, 7039, LV}, {7047, 7048, LV}, {7725, 7726, LV}, {7727, 7728, LV},
	{8263, 8264, LV}, {8265, 8266, LV}, {8365, 8366, LV}, {8367, 8368, LV},
	{9365, 9366, LV}, {9367, 9368, LV}, {9556, 9557, LV}, {9565, 9566, LV},
	{9863, 9864, LV}, {9872, 9873, LV}, {11139, 11140, LV}, {11146, 11147, LV},
	{11237, 11238, LV}, {11246, 11247, LV}, {12033, 12034, LV}, {17565, 17566, LV},
	{17574, 17575, LV}, {17705, 17706, LV}, {17714, 17715, LV}, {17998, 17999, LV},
	{18007, 18008, LV}, {20448, 20449, LV}, {20457, 20458, LV},
	{30033, 30035, LV}, {30034, 30036, LV}, {30037, 30039, LV}, {30038, 30040, LV},
	};
} // namespace

const std::unordered_map<uint16_t, uint16_t>& BotEngine::getDoorTable() {
	static const std::unordered_map<uint16_t, uint16_t> doors = [] {
		std::unordered_map<uint16_t, uint16_t> m;
		for (const auto& r : kBotDoorRows) {
			m.emplace(r.closedId, r.openId);
		}
		return m;
	}();
	return doors;
}

BotDoorKind BotEngine::doorKind(uint16_t id) {
	static const std::unordered_map<uint16_t, BotDoorKind> kinds = [] {
		std::unordered_map<uint16_t, BotDoorKind> m;
		for (const auto& r : kBotDoorRows) {
			m.emplace(r.closedId, r.kind);
		}
		return m;
	}();
	const auto it = kinds.find(id);
	return it == kinds.end() ? BotDoorKind::NONE : it->second;
}

bool BotEngine::doorAdmitsBot(BotDoorKind kind, uint16_t aid, uint32_t level) {
	switch (kind) {
		case BotDoorKind::QUEST:
			return aid != 0;
		case BotDoorKind::LEVEL:
			// A quest script's aid on a level-door item (Seven Keys, 23101) is no level gate: a bot passes.
			if (botnav::isQuestAidOnLevelDoor(aid)) {
				return true;
			}
			// level 0 = no bot in context (admin/debug callers): the static view, no level gate.
			return aid != 0 && (level == 0 || static_cast<int32_t>(level) >= static_cast<int32_t>(aid) - 1000);
		case BotDoorKind::NONE:
			return false;
		case BotDoorKind::KEY_LOCKED:
		case BotDoorKind::KEY:
		case BotDoorKind::CUSTOM:
			return true;
	}
	return false;
}

const char* BotEngine::doorKindName(BotDoorKind kind) {
	switch (kind) {
		case BotDoorKind::NONE: return "none";
		case BotDoorKind::KEY_LOCKED: return "key(locked)";
		case BotDoorKind::KEY: return "key";
		case BotDoorKind::CUSTOM: return "custom";
		case BotDoorKind::QUEST: return "quest";
		case BotDoorKind::LEVEL: return "level";
	}
	return "?";
}

// #328 item 5: closed OR open level door (the bot opens it, steps in, closing_door.lua puts it back).
uint16_t BotEngine::levelDoorReqAt(const Position& p) {
	static const std::unordered_set<uint16_t> levelIds = [] {
		std::unordered_set<uint16_t> s;
		for (const auto& r : kBotDoorRows) {
			if (r.kind == BotDoorKind::LEVEL) {
				s.insert(r.closedId);
				s.insert(r.openId);
			}
		}
		return s;
	}();
	const auto tile = g_game().map.getTile(p);
	if (!tile) {
		return 0;
	}
	const auto* items = tile->getItemList();
	if (!items) {
		return 0;
	}
	for (const auto& it : *items) {
		if (!it || !levelIds.contains(it->getID())) {
			continue;
		}
		const uint16_t aid = it->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID);
		if (aid > 1000 && !botnav::isQuestAidOnLevelDoor(aid)) {
			return static_cast<uint16_t>(aid - 1000);
		}
	}
	return 0;
}

// #328 item 5: gate_cells.csv (see gateCellLevel_). Optional: without it no storage gate is known, and
// only level doors (#344) give hunts a hard gate level.
void BotEngine::loadGateCellsCsv(std::unordered_map<Position, uint16_t>& out) {
	out.clear();
	const std::string path = std::string(BOT_AUTHORED_DIR) + "/gate_cells.csv";
	if (!std::filesystem::exists(path)) {
		if (!csvQuiet_) {
			botlog::warn("[BOT_CSV] {} missing: no storage gate gives a hunt a hard level", path);
		}
		return;
	}
	const auto t = BotCsvTable::load(path, { "x", "y", "z", "min_level" }, { "note" });
	for (size_t i = 0; i < t.rowCount(); i++) {
		const Position pos(
			static_cast<uint16_t>(t.getInt(i, "x", 1, 65535)),
			static_cast<uint16_t>(t.getInt(i, "y", 1, 65535)),
			static_cast<uint8_t>(t.getInt(i, "z", 0, 15)));
		const auto lvl = static_cast<uint16_t>(t.getInt(i, "min_level", 1, 65535));
		auto& slot = out[pos];
		slot = std::max(slot, lvl);
	}
	if (!csvQuiet_) {
		botlog::debug("[BotEngine] Loaded {} gate cells", out.size());
	}
}

// After buildZPortalGraph (whose buildLevelGate fed the level-door part of huntGateLevel_): a hunt
// whose route row stands on or beside a gate cell gets that cell's level as a hard gate, and levelMin
// is raised to it like #344 does for level doors.
void BotEngine::applyHuntGateCells() {
	uint32_t gated = 0, raised = 0;
	for (auto& script : huntScripts_) {
		uint16_t gate = 0;
		Position at {};
		auto scan = [&](const std::vector<Waypoint>& wps) {
			for (const auto& w : wps) {
				for (int32_t dx = -1; dx <= 1; dx++) {
					for (int32_t dy = -1; dy <= 1; dy++) {
						const Position c(static_cast<uint16_t>(w.pos.x + dx), static_cast<uint16_t>(w.pos.y + dy), w.pos.z);
						const auto it = gateCellLevel_.find(c);
						if (it != gateCellLevel_.end() && it->second > gate) {
							gate = it->second;
							at = c;
						}
					}
				}
			}
		};
		if (!gateCellLevel_.empty()) {
			scan(script.travelToWaypoints);
			scan(script.patrolWaypoints);
			scan(script.travelFromWaypoints);
		}
		if (gate == 0) {
			continue;
		}
		++gated;
		auto& slot = huntGateLevel_[script.id];
		slot = std::max(slot, gate);
		const bool raise = gate > script.levelMin;
		if (raise) {
			++raised;
			script.levelMin = gate;
		}
		botlog::debug("[GATE_LEVEL] hunt {} '{}' gate={} cell=({},{},{}){}", script.id, script.name, gate, at.x, at.y, at.z,
			raise ? fmt::format(" levelMin raised to {}", gate) : fmt::format(" levelMin {} kept", script.levelMin));
	}
	botlog::debug("[GATE_LEVEL] cells={} storage-gated hunts={} levelMin raised={} hunts with a hard gate (doors + cells)={}",
		gateCellLevel_.size(), gated, raised, huntGateLevel_.size());
}

int BotEngine::getPOIWeight(POIType type) const {
	// Reads cached values — refresh handled per-tick. See refreshLivenessCfgIfStale.
	const auto& c = livenessCfg_;
	switch (type) {
		case POIType::DEPOT:             return c.poiWeightDepot;
		case POIType::DEPOT_OUTSIDE:     return c.poiWeightDepotOutside;
		case POIType::TEMPLE:            return c.poiWeightTemple;
		case POIType::BOAT:              return c.poiWeightBoat;
		case POIType::SHOP:              return c.poiWeightShop;
		case POIType::NPC:               return c.poiWeightNpc;
		case POIType::ADVENTURER_STONE:  return c.poiWeightAdvStone;
		case POIType::WATER:             return c.poiWeightWater;
		case POIType::HOUSE:             return c.poiWeightHouse;
		case POIType::REWARD_SHRINE:     return c.poiWeightRewardShrine;
		case POIType::IMBUING_SHRINE:    return c.poiWeightImbuingShrine;
	}
	// No `default:` — deliberately. With one, a POIType added later and forgotten here compiles
	// cleanly, loads its config keys, builds its index, reports real data in its debug command, and
	// then contributes 0 to every weighted roll: the candidate can essentially never win, and
	// nothing in the build or the journal says why. Enumerating every case instead turns that into
	// a -Wswitch compile error, which is the only signal this failure mode has.
	return 0;
}

// Build dynamic spell tables from server registry + Lua file parsing
void BotEngine::buildSpellTables() {
	// Parse register_spells.lua matrices first — spells reference these via cardinal/diagonal
	// matrix pointers, so they must be loaded before resolved spells are built.
	areaMatrices_ = parseLuaAreaMatrices("data/scripts/lib/register_spells.lua");
	botlog::debug("[BotEngine] Parsed {} area matrices from register_spells.lua",
		areaMatrices_.size());

	// Parse Lua files for combat metadata
	auto parsedSpells = parseLuaSpellFiles("data/scripts/spells/attack");
	auto parsedRunes = parseLuaRuneFiles("data/scripts/runes");

	botlog::debug("[BotEngine] Parsed {} attack spell + {} rune definitions from Lua files",
		parsedSpells.size(), parsedRunes.size());

	// Build per-vocation spell lists from server registry + Lua metadata
	for (const uint8_t baseVoc : kBotBaseVocs) {
		resolvedSingleSpells_[baseVoc].clear();
		resolvedAoeSpells_[baseVoc].clear();
		const uint16_t promVocId = promotedVocId(baseVoc); // promoted vocation ID (monk 9 -> 10)

		for (const auto& [words, spell] : g_spells().getInstantSpells()) {
			// Must be available to this promoted vocation
			const auto& vocMap = spell->getVocMap();
			if (vocMap.find(promVocId) == vocMap.end()) continue;

			// Must be aggressive attack spell
			if (!spell->getAggressive()) continue;
			auto grp = spell->getGroup();
			if (grp != SPELLGROUP_ATTACK && grp != SPELLGROUP_ULTIMATESTRIKES
				&& grp != SPELLGROUP_BURSTS_OF_NATURE && grp != SPELLGROUP_GREAT_BEAMS)
				continue;

			// Join with parsed Lua metadata (key = spell words)
			auto metaIt = parsedSpells.find(spell->getWords());
			if (metaIt == parsedSpells.end()) continue;

			const auto& meta = metaIt->second;
			ResolvedSpell rs;
			// From server spell registry:
			rs.words = spell->getWords();
			rs.range = spell->getRange();
			rs.level = spell->getLevel();
			rs.magicLevel = spell->getMagicLevel();
			rs.needDirection = spell->getNeedDirection();
			rs.spellId = spell->getSpellId();
			rs.group = spell->getGroup();
			rs.secondaryGroup = spell->getSecondaryGroup();
			// From Lua parsing:
			rs.combatType = meta.combatType;
			rs.isAoe = meta.isAoe;
			rs.usesSkillFormula = meta.usesSkillFormula;
			rs.avgMlCoef = (meta.minMlCoef + meta.maxMlCoef) / 2.0;
			rs.avgConst = (meta.minConst + meta.maxConst) / 2.0;
			// #358: the spell's own formula, the DoT payload and needTarget (Divine Grenade).
			rs.needTarget = spell->getNeedTarget();
			rs.formulaLocals = meta.formulaLocals;
			rs.formulaMin = meta.formulaMin;
			rs.formulaMax = meta.formulaMax;
			rs.isDot = meta.isDot;
			rs.dotTotal = meta.dotTotal;
			rs.dotDurationMs = meta.dotDurationMs;
			rs.dotCondition = meta.dotCondition;
			// Area mapping:
			if (meta.isAoe) {
				rs.aoeAreaType = areaPatternToType(meta.areaPattern);
				rs.aoeAreaSize = areaPatternToSize(meta.areaPattern);
				rs.aoeInnerSize = areaPatternToInnerSize(meta.areaPattern); // 0 for non-RING
				rs.minTargets = 1; // allow AoE on single targets for behavior variety
				rs.areaPatternName = meta.areaPattern;
				// Bind matrix pointers if the parsed areas exist in our matrix table.
				// Falls back to enum-based predicate when matrix is null.
				if (auto it = areaMatrices_.find(meta.areaPattern); it != areaMatrices_.end()) {
					rs.cardinalMatrix = &it->second;
				}
				if (!meta.diagonalAreaPattern.empty()) {
					if (auto it = areaMatrices_.find(meta.diagonalAreaPattern); it != areaMatrices_.end()) {
						rs.diagonalMatrix = &it->second;
					}
				}
			}
			// Ultimate AoE: data-driven from the spell's own cooldown (see ULT_AOE_MIN_COOLDOWN_MS).
			rs.cooldownMs = spell->getCooldown();
			rs.isUltimateAoe = meta.isAoe && rs.cooldownMs >= ULT_AOE_MIN_COOLDOWN_MS;
			// #197: the monk ultimate is a 6-target CHAIN with a 24 s cooldown, so neither half of the
			// predicate marks it (chains parse as single-target). Listed explicitly.
			if (isExplicitUltimateAoe(rs.words)) {
				rs.isUltimateAoe = true;
			}

			rs.isChain = meta.isChain;
			rs.chainHop = meta.chainHop;
			rs.chainFromTarget = spell->getNeedTarget();
			rs.chainFirst = spell->getNeedCasterTargetOrDirection() ? 0 : meta.chainFirst; // that one starts at the target too

			if (meta.isAoe) {
				resolvedAoeSpells_[baseVoc].push_back(rs);
			} else {
				resolvedSingleSpells_[baseVoc].push_back(rs);
			}
		}
		std::string ultList;
		for (const auto* list : { &resolvedAoeSpells_[baseVoc], &resolvedSingleSpells_[baseVoc] }) {
			for (const auto& s : *list) {
				if (!s.isUltimateAoe) continue;
				ultList += fmt::format("{}'{}'(cd={}s area={})", ultList.empty() ? "" : " ", s.words,
					s.cooldownMs / 1000, s.areaPatternName.empty() ? "chain" : s.areaPatternName);
			}
		}
		std::string chainList;
		for (const auto& s : resolvedSingleSpells_[baseVoc]) {
			if (s.isChain) chainList += fmt::format("{}'{}'(hop={})", chainList.empty() ? "" : " ", s.words, s.chainHop);
		}
		botlog::debug("[BotEngine] Voc {}: {} single-target + {} AoE attack spells; ultimate AoE: {}; chain: {}",
			baseVoc, resolvedSingleSpells_[baseVoc].size(), resolvedAoeSpells_[baseVoc].size(),
			ultList.empty() ? "none" : ultList, chainList.empty() ? "none" : chainList);
		// #358: stable order (registry iteration order used to break score ties) and one startup line
		// per vocation naming every resolved spell: `f` = scored by its own formula, `c` = coefficient
		// fallback, `dot` = damage over time. tools/spell_matrix/spell_matrix.py lists the rest.
		std::string table;
		for (auto* list : { &resolvedSingleSpells_[baseVoc], &resolvedAoeSpells_[baseVoc] }) {
			std::stable_sort(list->begin(), list->end(),
				[](const ResolvedSpell& a, const ResolvedSpell& b) { return a.level != b.level ? a.level < b.level : a.words < b.words; });
			for (const auto& s : *list) {
				const char* how = s.isDot ? "dot" : (!s.formulaMin.empty() && !s.formulaMax.empty() ? "f" : "c");
				table += fmt::format("{}{}({}{})", table.empty() ? "" : " ", s.words, s.isAoe ? "aoe," : "", how);
			}
		}
		botlog::debug("[SPELL_TABLE] voc={} {}", baseVoc, table);
	}

	// Build resolved rune lists from parsed Lua data
	resolvedAoeRunes_.clear();
	resolvedSdRune_ = ResolvedRune{};
	for (const auto& [runeId, meta] : parsedRunes) {
		ResolvedRune rr;
		rr.runeId = runeId;
		rr.combatType = meta.combatType;
		rr.isAoe = meta.isAoe;
		rr.pzLock = meta.pzLock;
		rr.avgMlCoef = (meta.minMlCoef + meta.maxMlCoef) / 2.0;
		rr.avgConst = (meta.minConst + meta.maxConst) / 2.0;
		if (auto it = areaMatrices_.find(meta.areaPattern); it != areaMatrices_.end()) {
			rr.cardinalMatrix = &it->second;
		}
		if (!meta.diagonalAreaPattern.empty()) {
			if (auto it = areaMatrices_.find(meta.diagonalAreaPattern); it != areaMatrices_.end()) {
				rr.diagonalMatrix = &it->second;
			}
		}
		if (runeId == 3155) {
			resolvedSdRune_ = rr; // Sudden Death rune
		} else if (meta.isAoe) {
			resolvedAoeRunes_.push_back(rr);
		}
	}
	{
		std::string pzRunes;
		for (const auto& rr : resolvedAoeRunes_) {
			if (rr.pzLock) pzRunes += fmt::format("{}{}", pzRunes.empty() ? "" : ",", rr.runeId);
		}
		botlog::debug("[BotEngine] Resolved {} AoE runes + SD rune (id={}) pzLocking=[{}]",
			resolvedAoeRunes_.size(), resolvedSdRune_.runeId, pzRunes);
	}

	// BOT_PVP_REALISM: resolve haste spell words per vocation (strongest castable first).
	pvpResolveHasteSpells();

	// Self-check: log a few key matrices so we can verify parser correctness in journalctl.
	for (const char* name : {"AREA_SHORTWAVE3", "AREA_WAVE4", "AREA_WAVE5", "AREA_WAVE7",
			"AREA_SQUAREWAVE5", "AREA_BEAM5", "AREA_RING1_BURST3"}) {
		auto it = areaMatrices_.find(name);
		if (it == areaMatrices_.end()) {
			botlog::debug("[BotEngine] AreaMatrix {}: NOT FOUND", name);
			continue;
		}
		const auto& m = it->second;
		botlog::debug("[BotEngine] AreaMatrix {}: rows={} cols={} center=({},{}) anchor={{{}}} extent=row{}/col{}",
			name, m.cells.size(), m.cells.empty() ? 0 : m.cells[0].size(),
			m.centerRow, m.centerCol, (int)m.anchorValue,
			m.maxRowExtent, m.maxColExtent);
	}
}

const std::vector<RealHealSpell>& BotEngine::getHealSpells(uint8_t baseVoc) {
	// Spells ordered weakest to strongest (selection iterates backwards to pick strongest first)
	// Formulas taken directly from data/scripts/spells/healing/*.lua
	static const std::vector<RealHealSpell> mageHeals = {
		// exura (Light Healing) — level 8, cd 1s
		{8,   "exura",          1, 0.2, 1.4,   8,  0.2, 1.795, 11},
		// exura gran (Intense Healing) — level 20, cd 1s
		{20,  "exura gran",     1, 0.2, 3.184, 20,  0.2, 5.59,  35},
		// exura vita (Ultimate Healing) — level 30, cd 1s
		{30,  "exura vita",     1, 0.2, 6.8,   42,  0.2, 12.9,  90},
		// exura max vita (Restoration) — level 300, cd 6s
		{300, "exura max vita", 6, 0.28, 12.908, 61.6, 0.28, 15.106, 110.6},
	};
	static const std::vector<RealHealSpell> paladinHeals = {
		// exura (Light Healing) — level 8, cd 1s
		{8,   "exura",          1, 0.2, 1.4,  8,   0.2, 1.795, 11},
		// exura gran (Intense Healing) — level 20, cd 1s
		{20,  "exura gran",     1, 0.2, 3.184, 20,  0.2, 5.59,  35},
		// exura san (Divine Healing) — level 35, cd 1s
		{35,  "exura san",      1, 0.2, 7.22, 44,  0.2, 12.79, 79},
		// exura gran san (Salvation) — level 60, cd 1s
		{60,  "exura gran san", 1, 0.2, 12.0, 75,  0.2, 20.0,  125},
	};
	static const std::vector<RealHealSpell> knightHeals = {
		// exura ico (Wound Cleansing) — level 8, cd 1s
		{8,   "exura ico",      1, 0.2, 4.0,  25,  0.2, 7.95,  51},
		// exura med ico (Fair Wound Cleansing) — level 300, cd 1s
		{300, "exura med ico",  1, 0.4, 8.0,  50,  0.4, 15.9,  102},
		// exura gran ico (Intense Wound Cleansing) — level 80, cd 600s
		{80,  "exura gran ico", 600, 0.2, 70.0, 438, 0.2, 92.0, 544},
	};
	// #197 monk: exura gran tio (Spirit Mend, level 80, cd 1 s) uses the exura san coefficients.
	// exura mas nia is deliberately NOT here: it is a harmony SPENDER (monkEmergencyHeal / party).
	static const std::vector<RealHealSpell> monkHeals = {
		{8,   "exura",          1, 0.2, 1.4,   8,  0.2, 1.795, 11},
		{20,  "exura gran",     1, 0.2, 3.184, 20,  0.2, 5.59,  35},
		{80,  "exura gran tio", 1, 0.2, 7.22, 44,  0.2, 12.79, 79},
	};
	static const std::vector<RealHealSpell> empty;
	switch (baseVoc) {
		case 1: case 2: return mageHeals;
		case 3: return paladinHeals;
		case 4: return knightHeals;
		case BOT_BASE_VOC_MONK: return monkHeals;
		default: return empty;
	}
}

// (Legacy hardcoded CHAT_* arrays + getRandomChat removed in
// BOT_CHAT_LIVENESS_V2 — all call sites now go through tryEmitChat and the
// phrases.json corpus, gaining the observer gate, cooldowns and anti-repeat.)


// ============================================================================
// #358 spell coverage: formula evaluator, expected damage, cast counter
// ============================================================================

namespace {

// Recursive-descent evaluator over + - * / ( ), numbers and named variables. Lua's `player:getLevel()`
// is rewritten to `level` first; anything else that is not in the grammar fails the whole expression.
struct SpellExprParser {
	const std::string& s;
	const std::unordered_map<std::string, double>& vars;
	size_t i = 0;
	bool ok = true;

	void ws() {
		while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
	}
	double primary() {
		ws();
		if (i >= s.size()) { ok = false; return 0; }
		const char c = s[i];
		if (c == '(') {
			++i;
			const double v = expr();
			ws();
			if (i < s.size() && s[i] == ')') ++i; else ok = false;
			return v;
		}
		if (c == '-') { ++i; return -primary(); }
		if (c == '+') { ++i; return primary(); }
		if (std::isdigit(static_cast<unsigned char>(c)) || c == '.') {
			size_t j = i;
			while (j < s.size() && (std::isdigit(static_cast<unsigned char>(s[j])) || s[j] == '.')) ++j;
			double v = 0;
			try { v = std::stod(s.substr(i, j - i)); } catch (...) { ok = false; }
			i = j;
			return v;
		}
		if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
			size_t j = i;
			while (j < s.size() && (std::isalnum(static_cast<unsigned char>(s[j])) || s[j] == '_')) ++j;
			const std::string name = s.substr(i, j - i);
			i = j;
			const auto it = vars.find(name);
			if (it == vars.end()) { ok = false; return 0; }
			return it->second;
		}
		ok = false;
		return 0;
	}
	double term() {
		double v = primary();
		while (ok) {
			ws();
			if (i < s.size() && (s[i] == '*' || s[i] == '/')) {
				const char op = s[i++];
				const double r = primary();
				if (op == '*') v *= r;
				else if (r != 0) v /= r;
				else ok = false;
			} else break;
		}
		return v;
	}
	double expr() {
		double v = term();
		while (ok) {
			ws();
			if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
				const char op = s[i++];
				const double r = term();
				v = op == '+' ? v + r : v - r;
			} else break;
		}
		return v;
	}
};

std::string normaliseLuaExpr(std::string e) {
	static const std::pair<const char*, const char*> kRewrites[] = {
		{ "player:getLevel()", "level" }, { "creature:getLevel()", "level" },
		{ "player:getMagicLevel()", "maglevel" }, { "creature:getMagicLevel()", "maglevel" },
		{ "player:calculateFlatDamageHealing()", "flatDamageHealing" }, // monk scripts
	};
	for (const auto& [from, to] : kRewrites) {
		for (size_t p = e.find(from); p != std::string::npos; p = e.find(from, p)) {
			e.replace(p, std::strlen(from), to);
		}
	}
	return e;
}

// [SPELL_CASTS] counter. Only botSaySpell (this TU) touches it.
std::map<std::string, uint32_t> s_spellCastCounts; // "<VOC>:<words>" -> casts in this window
uint64_t s_spellCastTotal = 0;
int64_t s_spellCastWindowStartMs = 0;
constexpr int64_t SPELL_CASTS_WINDOW_MS = 600000;

const char* vocTag(uint16_t baseId) {
	switch (baseId) {
		case 1: return "MS";
		case 2: return "ED";
		case 3: return "RP";
		case 4: return "EK";
		case BOT_BASE_VOC_MONK: return "MK";
		default: return "NV";
	}
}

} // namespace

bool botEvalSpellFormula(const std::string& expr, const std::unordered_map<std::string, double>& vars, double& out) {
	if (expr.empty()) return false;
	const std::string e = normaliseLuaExpr(expr);
	SpellExprParser p { e, vars };
	const double v = p.expr();
	p.ws();
	if (!p.ok || p.i != e.size() || !std::isfinite(v)) return false;
	out = v;
	return true;
}

double BotEngine::spellExpectedDamage(const std::shared_ptr<Player>& player, const ResolvedSpell& spell) {
	if (!player) return 0;
	const int32_t level = static_cast<int32_t>(player->getLevel());
	const int32_t mlevel = static_cast<int32_t>(player->getMagicLevel());
	const auto weapon = player->getWeapon();
	const int32_t attackValue = weapon ? weapon->getAttack() : 7;
	const int32_t attackSkill = weapon ? player->getWeaponSkill(weapon) : player->getSkillLevel(SKILL_SWORD);
	if (spell.isDot) {
		return spell.dotTotal;
	}
	if (!spell.formulaMin.empty() && !spell.formulaMax.empty()) {
		std::unordered_map<std::string, double> vars {
			{ "level", level }, { "maglevel", mlevel }, { "magicLevel", mlevel }, { "magLevel", mlevel },
			{ "skill", attackSkill }, { "attack", attackValue }, { "factor", 1.0 },
			{ "flatDamageHealing", static_cast<double>(player->calculateFlatDamageHealing()) },
		};
		for (const auto& [name, e] : spell.formulaLocals) {
			double v = 0;
			if (botEvalSpellFormula(e, vars, v)) {
				vars[name] = v; // a local the grammar cannot read (math.*, wheel calls) stays unknown
			}
		}
		double mn = 0, mx = 0;
		if (botEvalSpellFormula(spell.formulaMin, vars, mn) && botEvalSpellFormula(spell.formulaMax, vars, mx)) {
			const double avg = (std::abs(mn) + std::abs(mx)) / 2.0;
			if (avg > 0) return avg;
		}
	}
	// Pre-#358 estimate (formula not readable).
	if (spell.usesSkillFormula) {
		return static_cast<double>(WeaponFormulas::getMaxMeleeDamage({ .level = static_cast<uint32_t>(level), .skill = static_cast<int32_t>(attackSkill), .attackFactor = 1.0f }, static_cast<int32_t>(attackValue))) * 0.5;
	}
	return spell.avgMlCoef > 0 ? estimateDamage(level, mlevel, spell.avgMlCoef, spell.avgConst)
	                           : static_cast<double>(level) / 5.0;
}

namespace {
struct SpellSkipLine {
	int64_t nextMs = 0;
	uint32_t pending = 0; // skips since the last line
};
std::map<std::pair<const void*, const void*>, SpellSkipLine> s_spellSkipLines; // (spell, why) storage
} // namespace

uint32_t botSpellSkipDue(const char* spell, const char* why) {
	auto& ln = s_spellSkipLines[{ spell, why }];
	++ln.pending;
	const int64_t now = OTSYS_TIME();
	if (now < ln.nextMs) return 0;
	const uint32_t n = ln.pending;
	ln.pending = 0;
	ln.nextMs = now + BOT_SPELL_SKIP_EVERY_MS;
	return n;
}

TalkActionResult_t botSaySpell(const std::shared_ptr<Player>& player, std::string& words) {
	const auto result = botcompat::saySpell(player, words);
	if (result != TALKACTION_BREAK || !player) {
		return result;
	}
	std::string key = words;
	if (const auto q = key.find('"'); q != std::string::npos) key.resize(q);
	while (!key.empty() && key.back() == ' ') key.pop_back();
	for (auto& ch : key) {
		if (ch == ' ') ch = '_'; // one token per spell in the journal line
	}
	// engine base vocation from the vocation id (Crystal's monk baseid is 5, not 9).
	const uint16_t vocId = player->getVocationId();
	const uint8_t baseVoc = vocId == 0 ? 0 : botBaseVocOf(vocId);
	++s_spellCastCounts[fmt::format("{}:{}", vocTag(baseVoc), key)];
	if (baseVoc == BOT_BASE_VOC_MONK) {
		++s_monkSpellCounts[key]; // #378: [MONK_STATS] casts=
	}
	++s_spellCastTotal;
	const int64_t now = OTSYS_TIME();
	if (s_spellCastWindowStartMs == 0) s_spellCastWindowStartMs = now;
	if (now - s_spellCastWindowStartMs >= SPELL_CASTS_WINDOW_MS) {
		std::string body;
		for (const auto& [k, n] : s_spellCastCounts) {
			body += fmt::format(" {}={}", k, n);
		}
		botlog::debug("[SPELL_CASTS] window={}s total={}{}", (now - s_spellCastWindowStartMs) / 1000,
			s_spellCastTotal, body);
		s_spellCastCounts.clear();
		s_spellCastTotal = 0;
		s_spellCastWindowStartMs = now;
	}
	return result;
}
