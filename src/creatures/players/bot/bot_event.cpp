/**
 * Bot players - seasonal event strategies (engine side).
 */

// ============================================================================
// bot_event.cpp -- playerbots take part in the core's seasonal events.
//
// The decision kernel is bot_eventcore.hpp (pure, unit-tested). This TU is the engine half:
//  - the WORLD ADAPTER reads each event's own state from the core (A Piece of Cake: the
//    `a_piece_of_cake` KV scope, the player bite storages, live Cake Golems near the raid spots;
//    Halloween: The Mutated Pumpkin creature west of Darashia). Nothing here runs or edits an
//    event: the Lua scripts own it, bots only act inside it like players;
//  - the JOIN BIN, called from doActivityReroll (live and virtual): an active event is one
//    option of the next-task roll (botEventJoinChancePct, per-event cap);
//  - the RUN: TRAVEL (startTravel, boats/carpets) -> APPROACH (authored leg with the NPC ride,
//    then a planner walk) -> PERFORM (the stage's strategy) -> LEAVE (the way back) -> reroll;
//  - the VIRTUAL TWIN: a hibernated bot travels with the virtual travel sim, then arrives on a
//    timer and stands at the site, so a player who walks up finds the crowd (proximity wake);
//  - telemetry `[EVENT]` and `/cavebot event ...`.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"
#include "creatures/monsters/monster.hpp"
#include "creatures/conditions/condition.hpp" // #52: the in-fight condition's ticks (inFightLeftMs)
#include "lua/creature/actions.hpp"
#include "game/movement/teleport.hpp" // the Percht Island boats: Teleport::getDestPos

#include <cctype>
#include <cstring>
#include <sstream>

using botevent::Act;
using botevent::EventId;
using botevent::Leg;
using botevent::Phase;

namespace {
	// The six calendar events (the block "Calendar events" further down). Every errand is the player's own (the
	// event's player KV, the core's Actions, an NPC dialog): awake only, as the Lightbearer and Santa.
	inline bool isCalEvent(EventId e) {
		return e >= EventId::SPRING_NESTS && e <= EventId::LULLABY_INFANT;
	}
	inline size_t calSlot(EventId e) {
		return isCalEvent(e) ? static_cast<size_t>(e) - static_cast<size_t>(EventId::SPRING_NESTS) : 0;
	}
	inline bool isCalAwakeOnly(EventId e) {
		return isCalEvent(e);
	}
} // namespace

namespace {

	// ---------------------------------------------------------------------------------------
	// Strategy table: locations and ids, copied from the core's own event config
	// (data-global/scripts/lib/a_piece_of_cake_config.lua, globalevents/others/halloween.lua,
	// startup/tables/tile.lua for the extraction spots) and the authored legs 2156/2157.
	// ---------------------------------------------------------------------------------------
	constexpr uint32_t TOWN_CARLIN = 6, TOWN_THAIS = 8, TOWN_EDRON = 11, TOWN_DARASHIA = 13, TOWN_LIBERTY = 14;

	// Cake Keep Isle: served from Edron. Region = Cormaya + the isle (past Captain Seahorse's boat).
	// Leg 2156: Edron -> Captain Seahorse 'cormaya' -> Cormaya south road. Leg 2157 the way back
	// (Pemaret 'edron'). Stand: the tower edge past the bridge (33301-33305, 32052-32059), so the crowd
	// does not block the bridge exit (scale run: a stand at the bridge end made walks detour into a hole).
	const botevent::Site kCakeIsle { "Cake Keep Isle", TOWN_EDRON, { 33255, 31940, 33400, 32110, 5, 8 }, 2156,
		                             { 33305, 32066, 7 }, 6, 2157, { 33202, 31807, 7 } };
	constexpr botevent::Pt kCakeBackLegStart { 33305, 32066, 7 }; // first row of leg 2157, the tower edge
	const botevent::Box kCakeTower { 33287, 32065, 33330, 32103, 7, 7 }; // CakeQuest.Config.TowerBoundingBox, EatingFloorZ
	constexpr uint16_t kCakeEdible[2] = { 12085, 12086 }; // CakeQuest.Items.CakeEdibleIds
	constexpr uint16_t kSubstance = 12143; // CakeQuest.Items.SweetAndSugarySubstance
	constexpr uint32_t ST_BITES = 43231, ST_LASTBITE = 43232, ST_WINSTART = 43233; // CakeQuest.PlayerStorage
	constexpr int32_t BITE_COOLDOWN_S = 90; // CakeQuest.Config.BITE_COOLDOWN_SECONDS
	constexpr int32_t MAX_BITES = 12; // CakeQuest.Config.MAX_BITES_PER_PLAYER_PER_WINDOW

	// Stage 1 raid cities (CakeQuest.Positions.Cities / BakersNPCs). The whole city is the region.
	struct RaidCity {
		botevent::Site site;
		Position spots[2];
		Position baker;
	};
	const RaidCity kRaid[5] = {
		{ { "Carlin raid", TOWN_CARLIN, { 32280, 31750, 32420, 31850, 7, 7 }, 0, { 32345, 31800, 7 }, 6, 0, {} },
		  { Position(32381, 31785, 7), Position(32310, 31789, 7) }, Position(32345, 31819, 7) },
		{ { "Thais raid", TOWN_THAIS, { 32290, 32190, 32420, 32290, 7, 7 }, 0, { 32356, 32230, 7 }, 6, 0, {} },
		  { Position(32324, 32216, 7), Position(32390, 32214, 7) }, Position(32348, 32272, 7) },
		{ { "Edron raid", TOWN_EDRON, { 33140, 31780, 33270, 31900, 7, 7 }, 0, { 33200, 31840, 7 }, 6, 0, {} },
		  { Position(33160, 31824, 7), Position(33222, 31880, 7) }, Position(33248, 31799, 7) },
		{ { "Darashia raid", TOWN_DARASHIA, { 33175, 32380, 33285, 32480, 7, 7 }, 0, { 33215, 32440, 7 }, 6, 0, {} },
		  { Position(33264, 32446, 7), Position(33195, 32463, 7) }, Position(33192, 32401, 7) },
		{ { "Liberty Bay raid", TOWN_LIBERTY, { 32270, 32780, 32395, 32890, 7, 7 }, 0, { 32320, 32830, 7 }, 6, 0, {} },
		  { Position(32317, 32835, 7), Position(32288, 32871, 7) }, Position(32375, 32798, 7) },
	};

	// Halloween: The Mutated Pumpkin spawns at one of three tiles west of Darashia (halloween.lua).
	// Darashia's surface is inside the region, so a bot in Darashia simply walks out. home = the
	// Darashia west exit (city_routes 'west.exit'): a bot that leaves (low health, time up) walks off
	// the fight before its next task instead of rerolling inside the pumpkin's area (debug arm 1).
	const botevent::Site kPumpkinSite { "Darashia west", TOWN_DARASHIA, { 33040, 32340, 33300, 32520, 7, 7 }, 0,
		                                { 33102, 32399, 7 }, 8, 0, { 33194, 32431, 7 } };
	const Position kPumpkinSpawns[3] = { Position(33115, 32397, 7), Position(33095, 32382, 7), Position(33091, 32417, 7) };
	constexpr const char* kPumpkinName = "the mutated pumpkin";

	// Full Moon: the Grimvale Mini World Change. Grimvale is an island off
	// Edron, reached with Cornell's boat (npc/cornell.lua 'grimvale' / 'edron'). Leg 2158: Edron ->
	// Cornell's Edron dock (33304,31719) -> Grimvale landing (33341,31691); leg 2159 the way back. The
	// region is the island's surface only (z7): the werecave floors below are a normal hunt, not the
	// event. grimvale_respawn_event.lua puts werebadgers / wereboars there at boot during the full moon.
	const botevent::Site kGrimvaleSite { "Grimvale surface", TOWN_EDRON, { 33315, 31660, 33360, 31700, 7, 7 }, 2158,
		                                 { 33340, 31686, 7 }, 4, 2159, { 33202, 31807, 7 } };
	constexpr botevent::Pt kGrimBackLegStart { 33341, 31690, 7 }; // first row of leg 2159, next to Cornell
	const Position kGrimPatrol[3] = { Position(33338, 31683, 7), Position(33349, 31672, 7), Position(33334, 31676, 7) };
	inline bool isWerecreatureName(const std::string &lowerName) {
		return lowerName == "werebadger" || lowerName == "wereboar" || lowerName == "werebear" || lowerName == "werewolf" || lowerName == "werefox";
	}
	// The Lightbearer (data-global/scripts/annual_events/lightbearer/lightbearer.lua). Site 0 is
	// Lucius in Yalahar (the magical torch), 1..2 the basins bots go to; `core` = the core's basin
	// index (0-based, BASINS in lightbearer.lua), `basin` = the basin item's tile. The other eight
	// basins are left to players: no planner way in (Dwacatra, Tarpit Tomb), synthetic bridges in the
	// only authored way (Forbidden Lands, hunt 1500), 700+ tile trips from any town (Hero Cave,
	// Hellgate, Plains of Havoc, Ramoa), or a levitate step bots fail (Formorgar: hunt 1234's
	// `exani hur up` at (32146,31081,5) returned 0 in the debug arm; the cause, the unquoted
	// parameter, is fixed in castLevitateSpell since #85 routes, Formorgar not re-added yet). Every leg below is botnavsim-checked.
	constexpr uint32_t TOWN_YALAHAR = 17;
	constexpr uint16_t kLbBasinId = 9043, kLbTorchId = 9042;
	constexpr int32_t LB_BASINS = botevent::lightbearer::BASINS;
	struct LbSite {
		botevent::Site site;
		int8_t core; // -1 = Lucius
		int32_t minLevel; // the basin's floor: its monsters (the official quest details) against the bot's level
		Position basin;
	};
	const LbSite kLbSite[3] = {
		// Lucius stands at his official spot in the Magician Quarter's north road (lightbearer.lua LUCIUS_YALAHAR).
		{ { "Lucius (Yalahar)", TOWN_YALAHAR, { 32740, 31000, 32960, 31330, 5, 8 }, 0, { 32892, 31093, 7 }, 3, 0, {} }, -1, 0, Position() },
		// Yalahar temple -> MQ basin: one planner walk (zroute PASS 610 tiles); Lucius -> basin PASS 268, back PASS 267.
		// Arrival radius 3, never below POI_ARRIVAL_DIST (3): the planner walk counts itself arrived within 3 tiles
		// of the stand, so with radius 2 a bot stopped 3 tiles out (the crowd took the inner tiles) re-planned at
		// once and spent its 4 walk tries in 3 s (2026-12-15 fix re-run: 9 of 79 runs stuck). The perform step
		// walks on to a tile next to the basin.
		{ { "Magician Quarter basin", TOWN_YALAHAR, { 32740, 31000, 32960, 31330, 5, 8 }, 0, { 32825, 31032, 8 }, 3, 0, { 32892, 31097, 7 } }, 9, 130,
		  Position(32824, 31032, 8) },
		// Darashia -> Drefia z11: leg 2181 (hunt 1211s way down) then a planner walk (PASS 53). Back: leg 2180 (rope up, hunt 1211's way home).
		{ { "Drefia basin", TOWN_DARASHIA, { 32975, 32355, 33075, 32430, 8, 12 }, 2181, { 33016, 32386, 11 }, 3, 2180, { 33213, 32454, 7 } }, 6, 50,
		  Position(33016, 32385, 11) },
	};
	constexpr uint8_t LB_SITES = 3;
	// crystal #52 round 3: via checkpoints for a Yalahar walk (Lucius, the Magician Quarter basin) that the planner
	// gave up on at once (fix re-run 2026-12-15: 8 runs spent their 4 walk tries in ~8 s from the streets). The
	// quarters are walled: botnavsim zroute temple -> Lucius (PASS 445 tiles) crosses them by 10 stairs / holes;
	// these are the landings of that route. A walk to the nearest unused one first, then the stand again (each
	// checkpoint at most once per run, a via walk spends no walk try).
	const Position kYalaharVia[] = { Position(32800, 31254, 7), Position(32867, 31199, 5), Position(32834, 31142, 7), Position(32863, 31105, 7),
		                             Position(32889, 31052, 7) };
	constexpr int64_t EVENT_WALK_FAST_MS = 15000; // a WALK leg that ends this soon, not 3 tiles from where it began, failed at once
	constexpr botevent::Pt kLbBackStart[LB_SITES] = { {}, {}, { 32997, 32397, 11 } }; // first row of each back leg
	constexpr int64_t LB_REACH_MS = 45000; // the tile next to the basin not reached in this long: try another, then give up
	constexpr int32_t LB_TRIES = 3; // torch uses the core did not count / tiles not reached, per basin
	constexpr int64_t LB_TILE_BUSY_MS = 30000; // every tile next to the basin taken this long: give the basin up
	struct LbPlayer {
		botevent::lightbearer::State s;
		int64_t readMs = 0;
		bool litFound = false; // the player KV `lit` belongs to this occurrence
	};

	constexpr const char* kGolemName = "cake golem";

	// Stage 3, Brutus' mark errand (#30). The cake base is what is left of the tower's ground floor
	// once it is eaten (CakeQuest.Items.CakeBaseIds; movements_cake_base_isle.lua puts the mark on a
	// player stepping on it). Brutus The Baker stands at the tower edge (CakeQuest.Positions.Brutus).
	// The machines are the stage-1 extraction tiles (kMachine; movements_extraction_spot.lua takes
	// the mark off). City order = the names the core keeps in the errand's visitedCities.
	constexpr uint16_t kCakeBaseFirst = 12090, kCakeBaseLast = 12095;
	const Position kBrutusPos(33303, 32064, 7);
	constexpr const char* kBrutusName = "brutus the baker";
	constexpr uint8_t MARK_SITE_ISLE = 5; // EventRun::site for stage 3: 0..4 a city's machine, 5 the isle
	constexpr const char* kMarkCity[5] = { "Carlin", "Thais", "Edron", "Darashia", "Liberty Bay" };
	constexpr int64_t MARK_STEP_WALK_MS = 45000; // a tile not reached in this long is given up (retry)
	constexpr int32_t MARK_STEP_TRIES = 3; // steps that the core did not count, or tiles not reached
	constexpr int64_t MARK_TILE_BUSY_MS = 30000; // every goal tile taken by someone else this long: fail
	// Stampede (Mini World Change): data-global/scripts/world_changes/stampede.lua keeps 16 Terrified
	// Elephants on the old raid strip (32825-32888, 32667-32675, z7) east of Port Hope while the change is
	// active (officially: near the Deeper Banuta shortcut, only during the change). Leg 2160: Port Hope temple
	// -> the jungle road -> the strip; leg 2161 the way back. Every pair walked / zrouted in botnavsim.
	constexpr uint32_t TOWN_PORT_HOPE = 15;
	const botevent::Site kStampedeSite { "Stampede strip", TOWN_PORT_HOPE, { 32815, 32655, 32898, 32687, 7, 7 }, 2160,
		                                 { 32850, 32670, 7 }, 4, 2161, { 32594, 32745, 7 } };
	constexpr botevent::Pt kStampedeBackLegStart { 32850, 32670, 7 }; // first row of leg 2161 (the stand)
	const Position kStampedePatrol[3] = { Position(32836, 32672, 7), Position(32860, 32669, 7), Position(32875, 32672, 7) };
	constexpr const char* kElephantName = "terrified elephant";

	// Fury Gates (Mini World Change): data-global/scripts/world_changes/fury_gates.lua loads, at boot and only
	// on a day the calendar rolled it, one city's overlay (world_changes/fury_gates/<city>.otbm) with the
	// gate (item 6116/6117, aid 9710) next to the city. Stepping on it takes a premium promoted level-60+
	// player to the Fury Dungeon under Edron (33290,31786,13); the archway north of the landing (33290,31785,13,
	// aid 9715, startup/tables/item.lua) takes them back to that city's exitPosition. The order is the
	// script's `gates` table (variant 1..10). Legs 2162..2171: town -> the exitPosition tile beside the gate;
	// the step onto the gate is Leg::STEP. The way out is a walk to the landing and a step on the archway.
	struct FuryGate {
		const char* city;
		botevent::Site site;
	};
	constexpr uint16_t kFuryGateAid = 9710;
	constexpr botevent::Box kFuryDungeon { 33250, 31740, 33390, 31865, 13, 14 };
	// The dungeon proper, for the no-run stray check: the landing room on z13 and the z14 caves (botnavsim wpchart,
	// offline proof run). kFuryDungeon is wider and takes in hunts 1246 / 1464 on z13 (x >= 33320).
	constexpr botevent::Box kFuryLandingRoom { 33280, 31778, 33310, 31805, 13, 13 };
	constexpr botevent::Box kFuryCaves { 33265, 31790, 33320, 31860, 14, 14 };
	constexpr botevent::Pt kFuryStand { 33290, 31812, 14 };
	const Position kFuryLanding(33290, 31786, 13); // where the gate puts the bot, south of the exit archway
	const Position kFuryExit(33290, 31785, 13); // the archway (aid 9715)
	const Position kFuryPatrol[4] = { Position(33280, 31810, 14), Position(33300, 31830, 14), Position(33290, 31845, 14), Position(33315, 31815, 14) };
	// site: name, town, region (the dungeon), leg, stand, r, back leg (none: the archway), home (the city's
	// exitPosition, where the archway lands), gate.
	const FuryGate kFury[10] = {
		{ "Ab'dendriel", { "Fury Dungeon via Ab'dendriel", 5, kFuryDungeon, 2162, kFuryStand, 4, 0, { 32680, 31720, 7 }, { 32680, 31719, 7 } } },
		{ "Ankrahmun", { "Fury Dungeon via Ankrahmun", 10, kFuryDungeon, 2163, kFuryStand, 4, 0, { 33269, 32841, 7 }, { 33268, 32841, 7 } } },
		{ "Carlin", { "Fury Dungeon via Carlin", 6, kFuryDungeon, 2164, kFuryStand, 4, 0, { 32263, 31848, 7 }, { 32263, 31847, 7 } } },
		{ "Darashia", { "Fury Dungeon via Darashia", 13, kFuryDungeon, 2165, kFuryStand, 4, 0, { 33304, 32371, 7 }, { 33303, 32371, 7 } } },
		{ "Edron", { "Fury Dungeon via Edron", 11, kFuryDungeon, 2166, kFuryStand, 4, 0, { 33221, 31923, 7 }, { 33221, 31922, 7 } } },
		{ "Kazordoon", { "Fury Dungeon via Kazordoon", 7, kFuryDungeon, 2167, kFuryStand, 4, 0, { 32575, 31981, 7 }, { 32575, 31980, 7 } } },
		{ "Liberty Bay", { "Fury Dungeon via Liberty Bay", 14, kFuryDungeon, 2168, kFuryStand, 4, 0, { 32348, 32693, 7 }, { 32348, 32692, 7 } } },
		{ "Port Hope", { "Fury Dungeon via Port Hope", 15, kFuryDungeon, 2169, kFuryStand, 4, 0, { 32530, 32712, 7 }, { 32530, 32711, 7 } } },
		{ "Thais", { "Fury Dungeon via Thais", 8, kFuryDungeon, 2170, kFuryStand, 4, 0, { 32265, 32164, 7 }, { 32264, 32164, 7 } } },
		{ "Venore", { "Fury Dungeon via Venore", 9, kFuryDungeon, 2171, kFuryStand, 4, 0, { 32834, 32082, 7 }, { 32834, 32081, 7 } } },
	};

	// Christmas: data-global/scripts/globalevents/others/christmas.lua, untouched.
	// Grynch raid: every hour between the server saves of Dec 20 and 28 one of 13 cities gets three waves of 25
	// Grynch Clan Goblins (+0, +2, +3 min) at random tiles of its box (`raidCities`, fromPos..toPos, every floor
	// of the range). Site = the city: town, region = the raid box (z one floor wider each way: the planner's
	// city routes step over z6 in Ankrahmun), stand = a walkable town-centre tile (the temple where it is on the
	// surface; Kazordoon's temple floor 11), arrive radius 12. No authored leg: travel to the town, then walk.
	constexpr int32_t GY_CITIES = 13;
	constexpr int32_t GY_SCAN_MARGIN = 10; // goblins flee: count them a little outside the box too
	constexpr const char* kGoblinName = "grynch clan goblin";
	constexpr int64_t GY_CHASE_MS = 45000; // a goblin fought this long without dying is given up (strong haste)
	constexpr int64_t GY_GOAL_MS = 60000; // a known goblin walked to this long without seeing it is given up
	struct GrynchCity {
		const char* name;
		botevent::Site site;
		botevent::Box box; // christmas.lua's raid box (min/max of fromPos, toPos)
	};
	const GrynchCity kGrynch[GY_CITIES] = {
		{ "Thais", { "Grynch raid Thais", 8, { 32283, 32144, 32457, 32297, 6, 10 }, 0, { 32369, 32241, 7 }, 12, 0, {} }, { 32283, 32144, 32457, 32297, 7, 9 } },
		{ "Carlin", { "Grynch raid Carlin", 6, { 32273, 31745, 32434, 31862, 6, 9 }, 0, { 32345, 31800, 7 }, 12, 0, {} }, { 32273, 31745, 32434, 31862, 7, 8 } },
		{ "Ab'Dendriel", { "Grynch raid Ab'Dendriel", 5, { 32571, 31574, 32748, 31714, 6, 11 }, 0, { 32732, 31634, 7 }, 12, 0, {} }, { 32571, 31574, 32748, 31714, 7, 10 } },
		{ "Venore", { "Grynch raid Venore", 9, { 32863, 32009, 33027, 32160, 6, 12 }, 0, { 32957, 32076, 7 }, 12, 0, {} }, { 32863, 32009, 33027, 32160, 7, 11 } },
		{ "Kazordoon", { "Grynch raid Kazordoon", 7, { 32539, 31876, 32682, 31996, 6, 13 }, 0, { 32649, 31925, 11 }, 12, 0, {} }, { 32539, 31876, 32682, 31996, 7, 12 } },
		{ "Darashia", { "Grynch raid Darashia", 13, { 33192, 32381, 33307, 32491, 6, 9 }, 0, { 33215, 32440, 7 }, 12, 0, {} }, { 33192, 32381, 33307, 32491, 7, 8 } },
		{ "Ankrahmun", { "Grynch raid Ankrahmun", 10, { 33058, 32762, 33253, 32898, 6, 9 }, 0, { 33139, 32854, 7 }, 12, 0, {} }, { 33058, 32762, 33253, 32898, 7, 8 } },
		{ "Port Hope", { "Grynch raid Port Hope", 15, { 32515, 32724, 32708, 32810, 6, 8 }, 0, { 32594, 32745, 7 }, 12, 0, {} }, { 32515, 32724, 32708, 32810, 7, 7 } },
		{ "Edron", { "Grynch raid Edron", 11, { 33145, 31748, 33361, 31931, 6, 11 }, 0, { 33200, 31840, 7 }, 12, 0, {} }, { 33145, 31748, 33361, 31931, 7, 10 } },
		{ "Liberty Bay", { "Grynch raid Liberty Bay", 14, { 32249, 32757, 32371, 32908, 6, 9 }, 0, { 32320, 32830, 7 }, 12, 0, {} }, { 32249, 32757, 32371, 32908, 7, 8 } },
		{ "Svargrond", { "Grynch raid Svargrond", 16, { 32150, 31040, 32369, 31246, 6, 8 }, 0, { 32212, 31132, 7 }, 12, 0, {} }, { 32150, 31040, 32369, 31246, 7, 7 } },
		{ "Yalahar", { "Grynch raid Yalahar", 17, { 32727, 31145, 32880, 31284, 6, 8 }, 0, { 32787, 31276, 7 }, 12, 0, {} }, { 32727, 31145, 32880, 31284, 7, 7 } },
		{ "Rathleton", { "Grynch raid Rathleton", 20, { 33576, 31875, 33697, 31946, 5, 8 }, 0, { 33594, 31899, 6 }, 12, 0, {} }, { 33576, 31875, 33697, 31946, 6, 7 } },
	};
	// Santa Claus (and his messenger) stand at `santaCities` of christmas.lua from boot while the calendar's
	// "christmas" window is active (Dec 12 -> Jan 1 here; officially: Dec 12 -> 31). Site = that Santa: town,
	// region = 40 tiles round him, three floors each way, stand = his tile (npc walkRadius 2), arrive radius 3.
	// Every Santa is botnavsim-routed from its town (zroute PASS, both ways; Ankrahmun from the surface).
	constexpr int32_t SANTA_N = 15;
	constexpr const char* kSantaName = "santa claus";
	constexpr int64_t SANTA_ABSENT_MS = 20000; // no Santa near his tile this long: `npc_absent`
	struct SantaCity {
		const char* city;
		uint32_t townId;
		Position pos;
	};
	const SantaCity kSantaCity[SANTA_N] = {
		{ "Ab'Dendriel", 5, Position(32656, 31660, 8) }, { "Ankrahmun", 10, Position(33069, 32881, 6) }, { "Carlin", 6, Position(32314, 31839, 8) },
		{ "Darashia", 13, Position(33235, 32480, 7) }, { "Edron", 11, Position(33192, 31813, 7) }, { "Farmine", 12, Position(32999, 31538, 10) },
		{ "Gray Beach", 18, Position(33448, 31314, 8) }, { "Kazordoon", 7, Position(32637, 31883, 9) }, { "Liberty Bay", 14, Position(32318, 32839, 7) },
		{ "Port Hope", 15, Position(32622, 32755, 7) }, { "Rathleton", 20, Position(33612, 31897, 6) }, { "Svargrond", 16, Position(32246, 31142, 7) },
		{ "Thais", 8, Position(32364, 32206, 7) }, { "Venore", 9, Position(32914, 32077, 9) }, { "Yalahar", 17, Position(32809, 31248, 7) },
	};
	botevent::Site santaSite(int32_t i) {
		const auto &s = kSantaCity[std::clamp(i, 0, SANTA_N - 1)];
		botevent::Site site;
		site.name = s.city;
		site.townId = s.townId;
		site.region = { s.pos.x - 40, s.pos.y - 40, s.pos.x + 40, s.pos.y + 40, std::max(0, s.pos.z - 3), std::min(15, s.pos.z + 3) };
		site.stand = { s.pos.x, s.pos.y, s.pos.z };
		if (s.townId == 10) {
			// Ankrahmun: Santa stands on a roof (z6) that the temple side reaches only by stairs up, a hole
			// down and stairs up again. The portal planner does not route through the goal's own floor
			// (zroute (33161,32850,6) -> Santa: NO-ROUTE; debug arm 2: `stuck` after 4 walk tries), so the
			// stand is the street below him (temple z8 -> here PASS 187, 3 hops) and the bot takes the
			// last stairs from there in eventSantaPerform (PASS 5).
			site.stand = { 33069, 32881, 7 };
		}
		site.arriveRadius = 3;
		return site;
	}
	const std::array<botevent::Site, SANTA_N> kSantaSite = [] {
		std::array<botevent::Site, SANTA_N> a {};
		for (int32_t i = 0; i < SANTA_N; ++i) {
			a[static_cast<size_t>(i)] = santaSite(i);
		}
		return a;
	}();
	// Winterlight Solstice: Percht Island, a boot-time map overlay inside the
	// window (data-global/scripts/annual_events/winterlight/winterlight.lua). There is no ferry NPC: the small boat at
	// Svargrond's harbour and the one at the island's west shore are teleport pieces (1756/1757) that
	// winterlight.lua points at the other side's landing while the event runs (officially: "use the small
	// boat that is anchored nearby Svargrond's harbor"). The way in is a planner walk in Svargrond to the
	// tile in front of the boat (Site::gateFront) and a step onto it (Leg::STEP, as a Fury Gate); the way
	// out is a walk to the island landing and a step onto the island boat, which lands at `home`. The
	// region is the overlay's island box; bots hunt its surface (z7) and never the quest rooms below
	// (lever room z9, bonfire room z8, throne room z9: percht_queen.lua, players only).
	constexpr uint32_t TOWN_SVARGROND = 16;
	const Position kWlBoatOut(32328, 31105, 7); // Svargrond boat piece -> the island landing
	const Position kWlIslandLanding(33775, 31111, 7); // where the Svargrond boat puts you (east of the island boat)
	const Position kWlBoatBack(33774, 31111, 7); // island boat piece -> Svargrond
	const Position kWlSvargrondLanding(32327, 31105, 7); // where the island boat puts you (west of the Svargrond boat)
	const botevent::Site kPerchtSite { "Percht Island", TOWN_SVARGROND, { 33740, 30980, 33920, 31145, 5, 9 }, 0, { 33790, 31100, 7 }, 4, 0,
		                               { 32327, 31105, 7 }, { 32328, 31105, 7 }, { 32327, 31105, 7 } };
	// The western surface, one walkable component of z7 with the landing (botnavsim zroute on a dump taken
	// with the overlay loaded: every pair in this order and every spot -> the landing PASS with 0 floor
	// changes). The east of the island is reached only over z6/z8 ramps, so it is left to players.
	constexpr size_t WL_PATROL_N = 7;
	const Position kWlPatrol[WL_PATROL_N] = { Position(33790, 31100, 7), Position(33800, 31090, 7), Position(33830, 31080, 7), Position(33820, 31060, 7),
		                                      Position(33785, 31050, 7), Position(33820, 31110, 7), Position(33850, 31110, 7) };

	// ---------------------------------------------------------------------------------------
	// World adapter cache + runtime switches + telemetry. Engine-lifetime (fresh on reload).
	// ---------------------------------------------------------------------------------------
	constexpr size_t EV_N = static_cast<size_t>(EventId::COUNT);
	struct EventWorld {
		int64_t nextRefreshMs = 0, nextKvMs = 0, nextPumpkinScanMs = 0, nextCakeScanMs = 0, nextSummaryMs = 0;
		bool cakeKvPresent = false;
		int32_t cakeStage = 0, cakeLayer = 0, cakeProgress = 0, golemsLured = 0, substances = 0;
		bool cakeWindow = false;
		int64_t cakeWindowStart = 0;
		std::array<int32_t, 5> golems {};
		std::vector<Position> cakeEdible;
		uint32_t pumpkinId = 0;
		Position pumpkinPos {};
		int32_t pumpkinHpPct = 0;
		int8_t enabledOverride = -1; // -1 = config, 0 off, 1 on
		std::array<int64_t, EV_N> forcedUntil {};
		// telemetry, totals since load
		std::array<uint64_t, EV_N> joins {}, arrives {}, leaves {}, aborts {};
		std::array<std::array<uint64_t, 9>, EV_N> verdicts {};
		// Full Moon: the scheduler's `full_moon` window (botcompat::eventView, data/XML/events.xml)
		// and the live surface census.
		int64_t nextMoonMs = 0;
		bool moonKvFound = false, moonKvActive = false;
		bool moonWeresSeen = false; // werecreatures seen on the surface during this full moon (latched until it ends)
		int64_t moonEndTs = 0;
		int32_t weresLive = 0;
		uint64_t wereKills = 0;
		uint64_t bites = 0, biteMiss = 0, kills = 0, looted = 0, delivered = 0, pumpkinKills = 0;
		std::map<std::string, uint64_t> endReasons;
		// Stage-2 cake tiles a bot could not reach (one shared scan feeds every bot, so a tile
		// walled in from this side would be picked again and again). Per run, cleared at its end.
		std::unordered_map<uint32_t, std::pair<Position, int64_t>> cakeChase; // guid -> tile, since
		std::unordered_map<uint32_t, std::vector<Position>> cakeSkip;
		uint64_t cakeUnreach = 0;
		// #3: each bot's cake bite storages as last read from its live Player (a hibernated bot has
		// none to ask; it takes no bites while hibernated, so the last live read stays true).
		std::unordered_map<uint32_t, botevent::cake::BiteState> biteCache;
		uint64_t fullFull = 0, fullCooldown = 0; // the FULL join verdict by cause
		uint64_t spared = 0; // #10: ambient bots that walked off a Cake Golem instead of fighting it
		// #30 stage 3 (Brutus' mark errand): the core's stage-3 keys, Brutus, the walkable cake base,
		// each bot's errand as last read from its KV, and the closed-loop counters.
		bool cakeBrutusActive = false, cakeEndCleaned = false;
		int64_t cakeRunId = 0, nextMarkKvMs = 0, nextBrutusScanMs = 0, nextBaseScanMs = 0;
		uint32_t brutusId = 0;
		Position brutusPos {};
		std::vector<Position> cakeBase;
		struct ErrandRead {
			botevent::cake::Errand e;
			int64_t readMs = 0;
			bool found = false;
		};
		std::unordered_map<uint32_t, ErrandRead> errand;
		uint64_t markIsle = 0, markMachine = 0, markDone = 0, markItems = 0, markCupcakes = 0, markHelps = 0, markGos = 0, markReads = 0;
		std::array<uint64_t, 5> markCity {};
		std::map<std::string, uint64_t> markFails;
		uint64_t markJoinDone = 0, markJoinBrutus = 0, markJoinAsleep = 0;
		std::vector<int32_t> markTripSec; // seconds from setting off to the core counting the step
		// Mini World Change adapters: the day's roll of each world change script (Stampede: KV `stampede` /
		// `active`; Fury Gates: the gate its overlay put on the map) and the live world (elephants on the
		// strip; which gate tile carries aid 9710).
		int64_t nextMwcMs = 0;
		bool stampKvFound = false, stampKvActive = false, stampSeen = false; // seen: latched for the occurrence
		int64_t stampEndTs = 0;
		int32_t elephantsLive = 0;
		uint64_t elephantKills = 0;
		bool furyKvFound = false, furyKvActive = false;
		int64_t furyEndTs = 0;
		int32_t furyGate = -1; // index into kFury of the gate on the map (-1 = none)
		int32_t furyLive = 0; // monsters alive in the dungeon
		uint64_t furyKills = 0, gateSteps = 0, gateBounces = 0, exitSteps = 0;
		std::unordered_map<uint32_t, std::string> mwcTarget; // guid -> name of the creature it fights (kill line)
		// The Lightbearer: the scheduler's `lightbearer` window (botcompat::eventView) and the core's world
		// state (KV `lightbearer`/`world`: result, each basin's last lighting), read every 10 s; each
		// bot's torch / lit basins as last read from its player KV; the closed-loop counters.
		int64_t nextLbMs = 0;
		bool lbKvFound = false, lbKvActive = false, lbWorldFound = false;
		int64_t lbOcc = 0, lbWorldOcc = 0;
		int32_t lbResult = -1; // -1 no state for this occurrence, 0 running, 1 won, 2 failed
		std::array<int64_t, 10> lbLitTs {};
		std::array<int32_t, 10> lbLightings {};
		std::unordered_map<uint32_t, LbPlayer> lbPlayers;
		uint64_t lbTorches = 0, lbLights = 0, lbUses = 0, lbGos = 0, lbTalks = 0, lbReads = 0, lbJoinDone = 0, lbJoinAsleep = 0;
		std::array<uint64_t, 10> lbByBasin {};
		std::map<std::string, uint64_t> lbFails;
		std::vector<int32_t> lbTripSec; // seconds from setting off to the core counting the lighting
		// Winterlight Solstice: the schedule (events.xml `winterlight`), both boats' teleport
		// destinations (winterlight.lua points them only with the island overlay loaded), the island census.
		int64_t nextWlMs = 0;
		bool wlKvFound = false, wlKvActive = false, wlBoat = false, wlBoatBack = false;
		int64_t wlEndTs = 0;
		int32_t wlLive = 0; // hostile island creatures (botevent::winterlight::isPrey) alive on the island
		std::array<uint64_t, 3> wlKills {}; // percht, schiach, baleful bunny: distinct creatures
		// Two bots on one creature both see it die: each run counts it, the world rows once (shared=).
		std::array<uint32_t, 32> wlKillIds {};
		size_t wlKillPos = 0;
		uint64_t wlSharedKills = 0;
		uint64_t wlStrandHome = 0; // awake bots moved off the island at a run end (should stay 0 outside GM drops)
		uint64_t wlBoatSteps = 0, wlBoatFails = 0, wlExitSteps = 0, wlExitFails = 0, wlRetreats = 0, wlApproachFails = 0, wlExitStuck = 0;
		std::vector<int32_t> wlTripSec; // seconds from the join to the arrival on the island
	};
	EventWorld s_ev;

	// Shared run guards (crystal #73 / #75 / #88, scale wave 2026-12-15) and their closed-loop counters,
	// printed as the `[EVENT] 60s guards` line. Thresholds:
	//   #73 defendResume= counts fights that no longer send a bot home: 0 `[STRANDED] ... why=defend_kill`
	//       inside a run (the arms measured 42 / 464 / 54).
	//   #75 a `stuck` / `exit_stuck` abort bans that (event, site) for the bot for STUCK_SITE_COOLDOWN_MS
	//       (stuckBans= / stuckSkip=): 0 repeated same-site stuck aborts per bot; a WALK leg that has not moved
	//       for EVENT_WALK_NOMOVE_MS is cut (nomoveCuts=), and a bot boxed in inside a house says
	//       `alana sio "<own name>"` once per run (houseEscapes= / houseEscapeFails=).
	//   #88 the Fury Dungeon's hole (z13) and stairs (z14) as explicit steps (furyFc=down/up/fail), and a run
	//       that still ends inside the dungeon is put out at the gate city (furyStrandHome=, should stay 0).
	//   #52 re-run (Lightbearer, 2026-12-15 fix arm: 29 of 97 runs stuck): a TOWN leg of a PZ-locked bot waits
	//       the lock out (pzWaits= / pzWaitExpired=; doTravel's pz_abort dropped the journey twice in a second,
	//       8 aborts), and a WALK leg close to a crowded stand re-aims at a free tile in the arrival radius
	//       (crowdRetargets=) or waits while all are taken (crowdWaits=, max EVENT_CROWD_WAITS x 4 s; 20 aborts
	//       at the Magician Quarter basin). Lightbearer and Stampede stuck <= 5 % of runs.
	//   #52 round 3 (fix re-run: 21 of 176 Lightbearer runs stuck): the walk-off goes to a quiet refuge
	//       (pzRefuge=stay/home/local/none, pzWaitDone=), a run casts no PZ-locking rune at a monster (pzRuneSkips=),
	//       and a Yalahar walk the planner gave up on at once goes through a via checkpoint (walkFastFails=,
	//       viaWalks=, viaOk=). Thresholds: pzWaitExpired <= 10 % of pzWaits, Lightbearer stuck <= 5 %.
	struct EventGuards {
		struct Ban {
			EventId ev = EventId::NONE;
			uint8_t site = 0;
			int64_t untilMs = 0;
		};
		std::unordered_map<uint32_t, std::vector<Ban>> bans; // guid -> sites given up `stuck`
		uint64_t defendResume = 0, stuckBans = 0, stuckSkip = 0, nomoveCuts = 0, houseEscapes = 0, houseEscapeFails = 0;
		uint64_t furyFcDown = 0, furyFcUp = 0, furyFcFails = 0, furyStrandHome = 0;
		uint64_t pzWaits = 0, pzWaitExpired = 0, crowdRetargets = 0, crowdWaits = 0, furyStray = 0, furyStrayRepeat = 0;
		// #52 round 3: the walk-off's refuge picks, waits that ended with the lock gone, PZ-locking runes not cast
		// at a monster during a run; WALK legs the planner gave up on at once, via-checkpoint walks and arrivals.
		uint64_t pzWaitDone = 0, pzRefugeStay = 0, pzRefugeHome = 0, pzRefugeLocal = 0, pzRefugeNone = 0, pzRuneSkips = 0;
		uint64_t walkFastFails = 0, viaWalks = 0, viaOk = 0, viaRoutes = 0, nearSteps = 0;
	};
	EventGuards s_guards;
	constexpr int64_t STUCK_SITE_COOLDOWN_MS = 30 * 60 * 1000;
	constexpr int64_t EVENT_WALK_NOMOVE_MS = 90000; // a WALK leg that has not moved 3+ tiles this long is cut
	constexpr int64_t EVENT_WALK_GAP_MS = 5000; // the watch not run this long (a fight owned the bot): start over
	constexpr uint8_t EVENT_CROWD_WAITS = 15; // 4 s each: one minute for a tile at a crowded stand
	constexpr int32_t EVENT_CROWD_REACH = 6; // tiles past the arrival radius from which the stand's crowd is checked
	// The Fury Dungeon's only floor change: a hole on z13 right over the stairs up on z14 (botnavsim zroute: hole
	// DOWN (33295,31797,13) -> lands (33295,31798,14); stairs UP (33295,31797,14) -> lands (33295,31796,13)).
	const Position kFuryHole(33295, 31797, 13);
	const Position kFuryStairs(33295, 31797, 14);
	constexpr uint8_t FURY_FC_MAX_TRIES = 4;
	constexpr int64_t FURY_STRAY_REPEAT_MS = 5 * 60 * 1000;
	std::unordered_map<uint32_t, int64_t> s_furyStrayMs; // guid -> last stray-out
	constexpr int64_t FURY_FC_WALK_MS = 45000; // the walk to a tile beside the hole / stairs (<= 20 tiles)
	constexpr int64_t CAKE_REACH_MS = 45000; // the stand is <= 10 tiles from every edible tile

	// Christmas: the scheduler's `christmas` window (botcompat::eventView: active, occ = its start), the live
	// goblins per raid city (3 s scan while the calendar is on or the raid forced), each city's raid episode
	// (first wave seen -> last wave over, botevent::christmas::cityRaided), the Santas on the map (30 s scan),
	// each bot's present claim as last read from its player KV, and the closed-loop counters.
	struct XmasCity {
		int32_t live = 0, prevLive = 0, peak = 0, spawnedEp = 0;
		int64_t episodeMs = 0, lastLiveMs = 0;
		std::vector<uint32_t> ids;
		std::vector<Position> pos;
		// Goblins a bot walked to for GY_GOAL_MS without a way there (`grynch unreachable`): christmas.lua drops
		// them on any tile of the box, inside houses and on roofs too. They are left out of `live` (and of every
		// bot's search), so a city whose other goblins are dead is cleared instead of holding its crowd at the
		// temple until the run's time is up (debug arm 3: Carlin kept live=2, both behind walls). Pruned each scan.
		std::unordered_set<uint32_t> stranded;
		int32_t bots = 0, incoming = 0; // event bots performing here / on their way (3 s count)
		uint64_t raids = 0, waves = 0, over = 0, botKills = 0, botKillsEp = 0;
	};
	struct XmasClaim {
		bool claimed = false;
		int64_t readMs = 0;
	};
	struct XmasWorld {
		int64_t nextKvMs = 0, nextScanMs = 0, nextSantaMs = 0;
		bool kvFound = false, kvActive = false;
		int64_t occ = 0;
		std::array<XmasCity, GY_CITIES> city;
		std::array<uint32_t, SANTA_N> santaId {};
		std::array<Position, SANTA_N> santaPos {};
		int32_t santas = 0;
		std::unordered_map<uint32_t, XmasClaim> claims;
		// Grynch closed loop: arrivals in a raided city (live, not the twin), the runs of those that made a
		// kill (engaged%), kills, chases given up, goals given up as unreachable, walk legs cut for a goblin in view.
		uint64_t arrivedLive = 0, engagedRuns = 0, kills = 0, giveups = 0, unreachable = 0, legCuts = 0, raids = 0, waves = 0, over = 0, spawnHook = 0;
		// Santa closed loop: talks, presents the core recorded, fails by reason, joins refused (claimed / asleep).
		uint64_t santaTalks = 0, presents = 0, joinClaimed = 0, joinAsleep = 0, reads = 0;
		std::map<std::string, uint64_t> santaFails;
		std::vector<int32_t> santaTripSec; // join -> the core's claim
		std::array<uint64_t, SANTA_N> presentsBy {};
	};
	XmasWorld s_xmas;
	inline bool gyCityRaided(size_t i, int64_t now) {
		const auto &c = s_xmas.city[i];
		return botevent::christmas::cityRaided(c.live, c.episodeMs, c.lastLiveMs, now);
	}
	inline bool isGoblin(const std::shared_ptr<Creature> &c) {
		return c && c->getMonster() && !c->isRemoved() && c->getHealth() > 0 && !c->getMaster() && strcasecmp(c->getName().c_str(), kGoblinName) == 0;
	}
	// The bot's present as the core keeps it: player KV `christmas` / `present` = the start of the Christmas
	// window it was handed out in (npc/santa_claus.lua). A missing key costs KVStore a DB read, hence the cache.
	bool santaClaimRead(uint32_t guid, const std::shared_ptr<Player> &player, int64_t maxAgeMs) {
		const int64_t now = OTSYS_TIME();
		auto &c = s_xmas.claims[guid];
		if (!player || (c.readMs != 0 && now - c.readMs < maxAgeMs)) {
			return c.claimed;
		}
		c.readMs = now;
		c.claimed = false;
		s_xmas.reads++;
		if (s_xmas.occ != 0) {
			if (const auto v = player->kv()->scoped("christmas")->get("present"); v) {
				c.claimed = std::llround(v->getNumber()) == s_xmas.occ;
			}
		}
		return c.claimed;
	}
	// Which Santa: the bot's own town's, else the shortest trip (markEtas' rule: ~0.4 s per tile, plus a
	// boat/carpet ride from another town). Only Santas the scan saw on the map.
	int32_t santaPick(const Position &at, uint32_t townId) {
		botevent::christmas::SantaIn in[SANTA_N];
		for (int32_t i = 0; i < SANTA_N; ++i) {
			const auto &s = kSantaSite[static_cast<size_t>(i)];
			in[i].present = s_xmas.santaId[static_cast<size_t>(i)] != 0;
			in[i].ownTown = townId == s.townId;
			const int32_t tiles = std::max(std::abs(at.x - s.stand.x), std::abs(at.y - s.stand.y));
			const bool here = s.region.contains({ at.x, at.y, at.z }) || townId == s.townId;
			in[i].etaSec = static_cast<int32_t>(botevent::virtualEtaMs(here ? tiles : std::min(tiles, 300), here ? 0 : 1) / 1000);
		}
		return botevent::christmas::pickSanta(in, SANTA_N);
	}
	std::string gyWorldStr(int64_t now) {
		std::string raided;
		int32_t live = 0;
		for (size_t i = 0; i < static_cast<size_t>(GY_CITIES); ++i) {
			const auto &c = s_xmas.city[i];
			live += c.live;
			if (c.episodeMs != 0 || c.live > 0) {
				raided += fmt::format("{}{}:live={},stranded={},peak={},sec={},botKills={}", raided.empty() ? "" : " ", kGrynch[i].name, c.live, c.stranded.size(),
				                      c.peak, c.episodeMs ? (now - c.episodeMs) / 1000 : 0, c.botKillsEp);
			}
		}
		return fmt::format("seasonalKv={} calendarActive={} occ={} goblinsLive={} raids={} waves={} over={} raided=[{}]", s_xmas.kvFound ? 1 : 0,
		                   s_xmas.kvActive ? 1 : 0, s_xmas.occ, live, s_xmas.raids, s_xmas.waves, s_xmas.over, raided);
	}
	std::string gyLoopStr() {
		std::string cities;
		for (size_t i = 0; i < static_cast<size_t>(GY_CITIES); ++i) {
			const auto &c = s_xmas.city[i];
			if (c.raids || c.bots || c.incoming || c.botKills) {
				cities += fmt::format(" {}:live={},bots={},incoming={},raids={},waves={},botKills={}", kGrynch[i].name, c.live, c.bots, c.incoming, c.raids, c.waves, c.botKills);
			}
		}
		return fmt::format("arrivedLive={} engagedRuns={} engaged={}% kills={} giveups={} unreachable={} legCuts={} spawnHook={} |{}", s_xmas.arrivedLive,
		                   s_xmas.engagedRuns, s_xmas.arrivedLive ? s_xmas.engagedRuns * 100 / s_xmas.arrivedLive : 0, s_xmas.kills, s_xmas.giveups, s_xmas.unreachable,
		                   s_xmas.legCuts, s_xmas.spawnHook, cities);
	}
	std::string santaLoopStr() {
		uint64_t fails = 0;
		std::string fs;
		for (const auto &[k, n] : s_xmas.santaFails) {
			fails += n;
			fs += fmt::format(" {}={}", k, n);
		}
		auto trips = s_xmas.santaTripSec;
		std::sort(trips.begin(), trips.end());
		std::string by;
		for (size_t i = 0; i < static_cast<size_t>(SANTA_N); ++i) {
			if (s_xmas.presentsBy[i]) {
				by += fmt::format("{}{}={}", by.empty() ? "" : ",", kSantaCity[i].city, s_xmas.presentsBy[i]);
			}
		}
		return fmt::format("santas={}/{} talks={} presents={} presentOk={}% fails={}{} byCity=[{}] join claimed={} asleep={} tripSec p50={} max={} reads={}", s_xmas.santas,
		                   SANTA_N, s_xmas.santaTalks, s_xmas.presents, (s_xmas.presents + fails) ? s_xmas.presents * 100 / (s_xmas.presents + fails) : 100, fails,
		                   fs.empty() ? std::string() : " (" + fs.substr(1) + ")", by, s_xmas.joinClaimed, s_xmas.joinAsleep, trips.empty() ? 0 : trips[trips.size() / 2],
		                   trips.empty() ? 0 : trips.back(), s_xmas.reads);
	}

	// ---------------------------------------------------------------------------------------
	// Stage 1 lure machine. A Cake Golem that steps on its
	// city's extraction tile (startup/tables/tile.lua: item 8886 with aid 43910..43914, two tiles
	// per city) is removed by movements_extraction_spot.lua and counts toward golemsLured. It must
	// WALK there chasing a player; a bot does exactly that: it draws a golem's aggro without hitting
	// it, walks the walk-cost field down to the machine at the golem's pace, and takes a stand from
	// which the golem's follow path ends on the extraction tile (botevent::cake::planStand).
	// ---------------------------------------------------------------------------------------
	struct CakeMachine {
		uint16_t aid;
		Position tiles[2]; // authored (tile.lua); verified / re-found at runtime around the baker
	};
	const CakeMachine kMachine[5] = {
		{ 43910, { Position(32346, 31822, 7), Position(32346, 31823, 7) } }, // Carlin
		{ 43911, { Position(32350, 32275, 7), Position(32350, 32276, 7) } }, // Thais
		{ 43912, { Position(33251, 31802, 7), Position(33251, 31803, 7) } }, // Edron
		{ 43913, { Position(33191, 32397, 7), Position(33191, 32398, 7) } }, // Darashia
		{ 43914, { Position(32377, 32801, 7), Position(32377, 32802, 7) } }, // Liberty Bay
	};
	// #30: one errand site per city machine: the raid city's box, stand = the machine (the last tiles
	// are walked by the step itself). No authored leg: travel to the town, then a city walk.
	const botevent::Site kMarkSite[5] = {
		{ "Carlin machine", TOWN_CARLIN, { 32280, 31750, 32420, 31850, 7, 7 }, 0, { 32346, 31822, 7 }, 4, 0, {} },
		{ "Thais machine", TOWN_THAIS, { 32290, 32190, 32420, 32290, 7, 7 }, 0, { 32350, 32275, 7 }, 4, 0, {} },
		{ "Edron machine", TOWN_EDRON, { 33140, 31780, 33270, 31900, 7, 7 }, 0, { 33251, 31802, 7 }, 4, 0, {} },
		{ "Darashia machine", TOWN_DARASHIA, { 33175, 32380, 33285, 32480, 7, 7 }, 0, { 33191, 32397, 7 }, 4, 0, {} },
		{ "Liberty Bay machine", TOWN_LIBERTY, { 32270, 32780, 32395, 32890, 7, 7 }, 0, { 32377, 32801, 7 }, 4, 0, {} },
	};
	constexpr int32_t GOLEM_DROP_PCT = 50; // cake_golem.lua: substance chance 50000 / 100000
	constexpr int32_t LURE_GOAL = 200, SUBSTANCE_GOAL = 200; // CakeQuest.Config
	constexpr int64_t LURE_AGGRO_MS = 20000; // no aggro within this: try another golem
	constexpr int64_t LURE_LOST_MS = 15000; // aggro lost this long: give the golem up
	constexpr int64_t LURE_STALL_MS = 40000; // the golem got no closer to the machine for this long
	constexpr int64_t LURE_DANCE_MS = 45000; // the last steps took this long
	constexpr int64_t LURE_FIELD_TTL_MS = 10 * 60 * 1000;
	constexpr int32_t LURE_DANCE_FIELD = 60; // golem this close (field cost, ~6 steps) -> last steps
	constexpr int32_t LURE_PICK_RADIUS = 10;
	constexpr int32_t LURE_MIN_HP_PCT = 70; // a golem below this is being fought: not a lure candidate
	constexpr int32_t LURE_MAX_HOPS = 2; // city switches per run: past it the bot waits in its city for the next raid
	constexpr int32_t LURE_CROWD_RADIUS = 3; // #10: other players this close to a golem make it a worse pick
	constexpr int32_t LURE_LOST_DIST = 12; // golem this far (or on another floor): `golem_lost`
	constexpr int32_t LURE_CLOSE = 6; // v4 (#31): `lure lostwhy` measures who moved since the pair was this close
	constexpr int32_t LURE_LEASH = 5; // v4 (#31): an autowalk that takes the lurer this far from its golem is stopped
	constexpr int64_t LURE_UNTICK_MS = 1500; // v4 (#31): a lure tick gap this long means something else drove the bot
	constexpr int32_t LURE_HANDOFF_DIST = 3; // v4 (#31): the idle lurer the golem turned to is this close to it

	struct CakeCityLure {
		std::vector<Position> machine; // the extraction tiles in use
		bool machineChecked = false, machineFound = false;
		botevent::cake::Field field;
		int64_t fieldBuiltMs = 0;
		int32_t fieldTiles = 0;
		int32_t prevLive = 0, spawned = 0, luredSince = 0;
		std::vector<Position> golemPos; // live golems of the city (3 s scan)
		int32_t bots = 0, lurers = 0, busy = 0; // event bots in the city (3 s scan)
		int32_t incoming = 0; // stage-1 runs on their way to the city (3 s scan): they take a lurer slot on arrival
		uint64_t starts = 0, aggro = 0, success = 0, failed = 0, switchesOut = 0;
		uint64_t capMoves = 0, capLeaves = 0, capToKill = 0; // #10 lurer cap: surplus bots moved / ended / turned killer
		uint64_t blockTries = 0, blockAggro = 0; // #10 aggro by blocking: block-tile approaches, aggro won from one
		// v3 (#31): golems not picked for another player within 1 tile; pass-round walks (golem between
		// the lurer and the machine); lures that found every downhill tile taken (boxed); golems handed
		// to an idle lurer the golem turned to; yield requests refused because the bot was luring;
		// golem_gone split by a corpse at the last tile (killed) vs extracted from 3-4 tiles off.
		uint64_t pickSkipCloser = 0, passes = 0, escapes = 0, boxed = 0, pushes = 0, narrow = 0, clears = 0, handoffs = 0, yieldRefused = 0, killed = 0, extractedFar = 0;
		std::map<std::string, uint64_t> fails;
		std::map<std::string, uint64_t> lostTo; // v3: who the golem turned to when aggro was lost
		// v4 (#31): why each `golem_lost` happened (`lure lostwhy` cause=), and the fixes' own counters:
		// walk legs cut because a lure was on, autowalks stopped on the leash, handoffs refused.
		std::map<std::string, uint64_t> lostWhy;
		uint64_t legCuts = 0, leashStops = 0, handoffRefused = 0;
	};
	enum class CakeLurePhase : uint8_t { NONE,
		                             AGGRO,
		                             DRAG,
		                             DANCE };
	const char* cakeLurePhaseName(CakeLurePhase p) {
		static const char* n[] = { "none", "aggro", "drag", "dance" };
		return n[static_cast<uint8_t>(p)];
	}
	// Per-bot lure state, next to the bot's EventRun (erased with the run).
	struct CakeLureRun {
		bool roleSet = false;
		bool roleForced = false; // `event role lure|kill` (test hook): the phase never flips it
		botevent::cake::Role role = botevent::cake::Role::KILL;
		CakeLurePhase phase = CakeLurePhase::NONE;
		uint32_t golemId = 0;
		Position golemPos {};
		int64_t startMs = 0, phaseMs = 0, progressMs = 0, lostSinceMs = 0, noCandSinceMs = 0, killIdleSinceMs = 0, nextLogMs = 0;
		uint16_t bestField = botevent::cake::FIELD_INF;
		int32_t kvAtStart = 0;
		std::vector<uint32_t> skip; // golems given up on this run
		int32_t lures = 0, fails = 0;
		int32_t cityHops = 0; // city switches this run (capped at LURE_MAX_HOPS)
		Position stand {}, via {};
		Position planFor {}; // golem tile the stand was planned for
		int32_t planMoves = 0;
		uint64_t danceNoPlan = 0;
		bool boxedLogged = false; // v3: one `lure boxed` line per lure
		const char* lostKind = "none"; // v3: who the golem first turned to when aggro was lost
		int32_t lostThiefDist = -1;
		int64_t lastEscapeMs = 0; // v3: last pack-escape step
		bool pushLogged = false; // #31: one `lure push` line per lure
		uint32_t clearId = 0; // #31: a city critter (rat, dog, cat) the bot hits because it boxes the lurer in
		int64_t clearMs = 0;
		Position stillPos {}; // #31: the bot's tile since stillSinceMs (unbox only when it stands still)
		int64_t stillSinceMs = 0;
		int32_t lastHpPct = 100; // v3: the golem's health when last seen (golem_gone: killed or extracted)
		// v4 (#31) loss telemetry: the last lure tick, the last move the lure made, the last time the
		// golem was within LURE_CLOSE of the bot (both positions), and why the run was not ticked.
		int64_t lastTickMs = 0, lastMoveMs = 0, closeMs = 0, handoffMs = 0, untickMs = 0;
		const char* lastMove = "none";
		const char* untickWhy = "none";
		int32_t walkStartDist = 0; // v4 leash: golem distance when the last move was issued
		Position closeBot {}, closeGolem {};
	};
	struct CakeLureWorld {
		std::array<CakeCityLure, 5> city;
		std::unordered_map<uint32_t, uint32_t> claim; // golem creature id -> lurer guid
		std::unordered_map<uint32_t, CakeLureRun> runs; // bot guid -> lure state
		int32_t sharePct = 0, held = 0;
		botevent::cake::Stage1Phase phase = botevent::cake::Stage1Phase::KILL;
		int64_t phaseSinceMs = 0;
		uint64_t switches = 0, rolesToLure = 0, rolesToKill = 0;
	};
	CakeLureWorld s_cakeLure;
	// #31 stay-until-done: when golems were last seen per raid city, and the grace that bridges two raid waves.
	std::array<int64_t, 5> s_cakeWorkSeenMs {};
	uint64_t s_stayHolds = 0;
	constexpr int64_t STAY_GRACE_MS = 180000;
	// v4 (#31): a lure starts (a pick or a handoff): clear the loss telemetry.
	void lureTelemetryReset(CakeLureRun &L, const char* move, int64_t now, bool handoff, int32_t distNow) {
		L.walkStartDist = distNow;
		L.lastTickMs = L.closeMs = L.untickMs = 0;
		L.lastMoveMs = now;
		L.lastMove = move;
		L.untickWhy = "none";
		L.handoffMs = handoff ? now : 0;
		L.closeBot = L.closeGolem = {};
	}
	constexpr int32_t DISPLACED_MARGIN = 20; // tiles outside the site region before a run is given up

	inline int32_t evCheb(const Position &a, const Position &b) {
		return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)), std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
	}
	inline botevent::Pt toPt(const Position &p) {
		return { p.x, p.y, p.z };
	}
	inline Position toPos(const botevent::Pt &p) {
		return Position(static_cast<uint16_t>(p.x), static_cast<uint16_t>(p.y), static_cast<uint8_t>(p.z));
	}
	inline std::string lower(std::string s) {
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}
	inline size_t evIdx(EventId e) {
		return static_cast<size_t>(e) < EV_N ? static_cast<size_t>(e) : 0;
	}
	// Fury Gates: which of the 10 gate tiles carries the gate (an item with aid 9710), -1 = none.
	int32_t scanFuryGate() {
		for (int32_t i = 0; i < 10; ++i) {
			const auto &g = kFury[i].site.gate;
			const auto tile = g_game().map.getTile(Position(static_cast<uint16_t>(g.x), static_cast<uint16_t>(g.y), static_cast<uint8_t>(g.z)));
			if (!tile) {
				continue;
			}
			if (const auto* items = tile->getItemList()) {
				for (const auto &it : *items) {
					if (it && it->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID) == kFuryGateAid) {
						return i;
					}
				}
			}
		}
		return -1;
	}
	// A creature a bot may hunt in the Fury Dungeon: a monster that is no one's summon, inside the dungeon.
	bool isFuryPrey(const std::shared_ptr<Creature> &m) {
		return m && m->getMonster() && !m->isRemoved() && m->getHealth() > 0 && !m->getMaster() && kFuryDungeon.contains(toPt(m->getPosition()));
	}
	// Winterlight: a boat piece whose teleport currently points at `dest` (winterlight.lua sets it only
	// inside the window with the island overlay loaded; else 0,0,0, and outside a boot inside the window
	// the island tiles are not there at all).
	bool wlBoatPointsAt(const Position &piece, const Position &dest) {
		const auto tile = g_game().map.getTile(piece);
		if (!tile) {
			return false;
		}
		const auto tp = tile->getTeleportItem();
		return tp && tp->getDestPos() == dest;
	}
	// A creature a bot hunts on Percht Island: a hostile island creature (no Bonny Bunny, no snowman, nothing
	// of the queen's fight), no one's summon, on the island.
	bool isPerchtPrey(const std::shared_ptr<Creature> &m) {
		return m && m->getMonster() && !m->isRemoved() && m->getHealth() > 0 && !m->getMaster() && kPerchtSite.region.contains(toPt(m->getPosition()))
			&& botevent::winterlight::isPrey(lower(m->getName()));
	}
	std::string wlClosedLoopStr() {
		const uint64_t steps = s_ev.wlBoatSteps, fails = s_ev.wlBoatFails;
		const uint64_t arr = s_ev.arrives[static_cast<size_t>(EventId::WINTERLIGHT)];
		auto trips = s_ev.wlTripSec;
		std::sort(trips.begin(), trips.end());
		return fmt::format("boatSteps={} boatFails={} boatOk={}% exitSteps={} exitFails={} exitStuck={} strandHome={} arrives={} approachFails={} arriveOk={}% "
		                   "kills percht={} schiach={} baleful={} shared={} retreats={} tripSec p50={} max={}",
		                   steps, fails, (steps + fails) ? steps * 100 / (steps + fails) : 100, s_ev.wlExitSteps, s_ev.wlExitFails, s_ev.wlExitStuck, s_ev.wlStrandHome, arr,
		                   s_ev.wlApproachFails, (arr + s_ev.wlApproachFails) ? arr * 100 / (arr + s_ev.wlApproachFails) : 100, s_ev.wlKills[0], s_ev.wlKills[1],
		                   s_ev.wlKills[2], s_ev.wlSharedKills, s_ev.wlRetreats, trips.empty() ? 0 : trips[trips.size() / 2], trips.empty() ? 0 : trips.back());
	}
	inline bool isEdibleId(uint16_t id) {
		return id == kCakeEdible[0] || id == kCakeEdible[1];
	}
	bool tileHasEdible(const std::shared_ptr<Tile> &tile) {
		if (!tile) {
			return false;
		}
		if (const auto g = tile->getGround(); g && isEdibleId(g->getID())) {
			return true;
		}
		if (const auto* items = tile->getItemList()) {
			for (const auto &it : *items) {
				if (it && isEdibleId(it->getID())) {
					return true;
				}
			}
		}
		return false;
	}
	std::shared_ptr<Item> edibleItemAt(const Position &pos) {
		const auto tile = g_game().map.getTile(pos);
		if (!tile) {
			return nullptr;
		}
		if (const auto* items = tile->getItemList()) {
			for (const auto &it : *items) {
				if (it && isEdibleId(it->getID())) {
					return it;
				}
			}
		}
		if (const auto g = tile->getGround(); g && isEdibleId(g->getID())) {
			return g;
		}
		return nullptr;
	}
	bool standable(const Position &pos, uint32_t selfId) {
		const auto tile = g_game().map.getTile(pos);
		if (!tile || !tile->getGround() || tile->hasFlag(TILESTATE_BLOCKSOLID) || tile->hasFlag(TILESTATE_FLOORCHANGE)) {
			return false;
		}
		const auto c = tile->getTopCreature();
		return !c || c->getID() == selfId;
	}
	// crystal #52 round 3: the PZ walk-off's refuge. Hostile monsters (no player's summons) on pos's floor
	// within r tiles; a refuge is a standable, non-PZ, non-house tile with none within PZ_REFUGE_QUIET.
	constexpr int32_t PZ_REFUGE_QUIET = 7;
	constexpr int32_t PZ_REFUGE_RADIUS = 14;
	constexpr uint8_t PZ_REFUGE_MAX_PICKS = 8;
	// The PZ wait never runs past this from its start. Above the 15 min white-skull lock (config whiteSkullTime): a bot
	// that killed a player just before the join keeps its in-fight condition that long (Player::onKilledCreature,
	// official), so it waits the skull lock out in its refuge (round 3 arm 4: 2 of 4 waits were such bots).
	constexpr int64_t PZ_WAIT_MAX_MS = 17 * 60 * 1000;
	int64_t inFightLeftMs(const std::shared_ptr<Player> &p) {
		const auto c = p ? p->getCondition(CONDITION_INFIGHT, CONDITIONID_DEFAULT) : nullptr;
		return c ? std::max<int64_t>(int64_t { 0 }, static_cast<int64_t>(c->getDuration())) : 0;
	}
	int32_t hostilesNear(const Position &pos, int32_t r) {
		int32_t n = 0;
		for (const auto &m : Spectators().find<Monster>(pos, false, r, r, r, r)) {
			if (!m || m->isRemoved() || m->getHealth() <= 0 || m->getPosition().z != pos.z) {
				continue;
			}
			if (const auto master = m->getMaster(); master && master->getPlayer()) {
				continue;
			}
			n++;
		}
		return n;
	}
	bool refugeTile(const Position &pos, uint32_t selfId) {
		if (!standable(pos, selfId)) {
			return false;
		}
		const auto tile = g_game().map.getTile(pos);
		return tile && !tile->hasFlag(TILESTATE_PROTECTIONZONE) && !tile->getHouse();
	}
	std::shared_ptr<Container> substanceCorpse(const Position &pos, std::shared_ptr<Item>* outItem) {
		const auto tile = g_game().map.getTile(pos);
		if (!tile) {
			return nullptr;
		}
		const auto* items = tile->getItemList();
		if (!items) {
			return nullptr;
		}
		for (const auto &it : *items) {
			const auto c = it ? it->getContainer() : nullptr;
			if (!c) {
				continue;
			}
			for (const auto &inner : c->getItemList()) {
				if (inner && inner->getID() == kSubstance) {
					if (outItem) {
						*outItem = inner;
					}
					return c;
				}
			}
		}
		return nullptr;
	}
	std::shared_ptr<Creature> nearestMonsterNamed(const Position &at, const char* name, int32_t radius) {
		std::shared_ptr<Creature> best;
		int32_t bestD = INT32_MAX;
		for (const auto &spec : Spectators().find<Monster>(at, false, radius, radius, radius, radius)) {
			if (!spec || spec->isRemoved() || spec->getHealth() <= 0 || spec->getPosition().z != at.z) {
				continue;
			}
			if (lower(spec->getName()) != name) {
				continue;
			}
			const int32_t d = evCheb(spec->getPosition(), at);
			if (d < bestD) {
				bestD = d;
				best = spec;
			}
		}
		return best;
	}
	void noteEnd(const char* reason) {
		s_ev.endReasons[reason]++;
	}
	// The core's per-player bite bookkeeping (actions_cake_bite.lua), cached per guid (#3).
	botevent::cake::BiteState cakeBiteRead(uint32_t guid, const std::shared_ptr<Player> &player) {
		if (!player) {
			const auto it = s_ev.biteCache.find(guid);
			return it != s_ev.biteCache.end() ? it->second : botevent::cake::BiteState {};
		}
		botevent::cake::BiteState b;
		b.bites = std::max(0, player->getStorageValue(ST_BITES));
		b.winStart = player->getStorageValue(ST_WINSTART);
		b.lastBite = std::max(0, player->getStorageValue(ST_LASTBITE));
		s_ev.biteCache[guid] = b;
		return b;
	}

	// #30: the player's Brutus errand as the core stores it (CakeQuest.getBrutusErrand): KV
	// `a_piece_of_cake.brutusErrand` = { runId, started, stepIsleArmed, visitedCities = { "Edron", ... },
	// itemRewardGiven, cupcakeRewardGiven }. A runId other than this occurrence's questStartedAt is a
	// fresh errand (the core starts over the same way). Read only, cached per guid for maxAgeMs: a
	// key that does not exist yet costs KVStore a DB read on every get.
	bool kvMapFlag(const MapType &m, const char* key) {
		const auto it = m.find(key);
		if (it == m.end() || !it->second) {
			return false;
		}
		if (std::holds_alternative<BooleanType>(it->second->getVariant())) {
			return it->second->get<BooleanType>();
		}
		return it->second->getNumber() != 0.0;
	}
	int32_t markCityIndex(const std::string &name) {
		for (int32_t i = 0; i < 5; ++i) {
			if (name == kMarkCity[i]) {
				return i;
			}
		}
		return -1;
	}
	botevent::cake::Errand errandRead(uint32_t guid, const std::shared_ptr<Player> &player, int64_t maxAgeMs, bool* found = nullptr) {
		const int64_t now = OTSYS_TIME();
		auto &c = s_ev.errand[guid];
		if (!player || (c.readMs != 0 && now - c.readMs < maxAgeMs)) {
			if (found) {
				*found = c.found;
			}
			return c.e;
		}
		c.readMs = now;
		c.e = {};
		c.found = false;
		s_ev.markReads++;
		const auto v = player->kv()->scoped("a_piece_of_cake")->get("brutusErrand");
		if (v && std::holds_alternative<MapType>(v->getVariant())) {
			const auto &m = std::get<MapType>(v->getVariant());
			int64_t runId = 0;
			if (const auto it = m.find("runId"); it != m.end() && it->second) {
				runId = std::llround(it->second->getNumber());
			}
			if (runId == s_ev.cakeRunId) {
				c.found = true;
				c.e.started = kvMapFlag(m, "started");
				c.e.armed = kvMapFlag(m, "stepIsleArmed");
				c.e.item = kvMapFlag(m, "itemRewardGiven");
				c.e.cupcake = kvMapFlag(m, "cupcakeRewardGiven");
				// An empty Lua table is stored as a map, a filled one as an array of city names.
				if (const auto it = m.find("visitedCities"); it != m.end() && it->second && std::holds_alternative<ArrayType>(it->second->getVariant())) {
					for (const auto &w : std::get<ArrayType>(it->second->getVariant())) {
						if (std::holds_alternative<StringType>(w.getVariant())) {
							const int32_t ci = markCityIndex(std::get<StringType>(w.getVariant()));
							if (ci >= 0) {
								c.e.visited = static_cast<uint8_t>(c.e.visited | (1u << ci));
							}
						}
					}
				}
			}
		}
		if (found) {
			*found = c.found;
		}
		return c.e;
	}
	bool isCakeBaseId(uint16_t id) {
		return id >= kCakeBaseFirst && id <= kCakeBaseLast;
	}
	// A cake base tile a player can step on now (ground or an item of the base ids, nothing edible
	// left on it, nothing solid).
	bool cakeBaseWalkable(const Position &p) {
		const auto tile = g_game().map.getTile(p);
		if (!tile || !tile->getGround() || tile->hasFlag(TILESTATE_BLOCKSOLID) || tile->hasFlag(TILESTATE_FLOORCHANGE) || tileHasEdible(tile)) {
			return false;
		}
		if (isCakeBaseId(tile->getGround()->getID())) {
			return true;
		}
		if (const auto* items = tile->getItemList()) {
			for (const auto &it : *items) {
				if (it && isCakeBaseId(it->getID())) {
					return true;
				}
			}
		}
		return false;
	}
	const char* markSiteName(uint8_t s) {
		return s >= MARK_SITE_ISLE ? "Cake Keep Isle" : kMarkCity[std::min<uint8_t>(s, 4)];
	}
	std::string markVisitedStr(uint8_t m) {
		std::string out;
		for (int32_t i = 0; i < 5; ++i) {
			if ((m >> i) & 1) {
				out += out.empty() ? "" : ",";
				out += kMarkCity[i];
			}
		}
		return out.empty() ? std::string("-") : out;
	}
	// Trip estimate to each city's machine from where the bot is (pickCity's: ~0.4 s per tile plus
	// one boat/carpet ride from another town).
	void markEtas(const Position &at, uint32_t townId, int32_t* eta) {
		for (size_t i = 0; i < 5; ++i) {
			const auto &site = kMarkSite[i];
			const int32_t tiles = evCheb(at, toPos(site.stand));
			const bool here = site.region.contains(toPt(at)) || townId == site.townId;
			eta[i] = static_cast<int32_t>(botevent::virtualEtaMs(here ? tiles : std::min(tiles, 300), here ? 0 : 1) / 1000);
		}
	}

	// ---- The Lightbearer (#52) helpers ------------------------------------------------------
	// Minutes the core's basin `core` has left (lightbearer.lua remaining(): last lit + 180 min).
	int32_t lbMinutesLeft(int32_t core, int64_t nowTs) {
		const int64_t l = s_ev.lbLitTs[static_cast<size_t>(core)];
		return l > 0 ? static_cast<int32_t>(std::max<int64_t>(0, (l + 10800 - nowTs) / 60)) : 180;
	}
	// The bot's torch and lit basins as the core keeps them: the magical torch in its inventory,
	// AnnualEvents.claim's player KV `lightbearer`/`claim-torch` (= this occurrence: Lucius gave it its one torch) and the
	// player KV `lightbearer`/`lit` = { occ, mask }.
	const LbPlayer &lbPlayerRead(uint32_t guid, const std::shared_ptr<Player> &player, int64_t maxAgeMs) {
		const int64_t now = OTSYS_TIME();
		auto &c = s_ev.lbPlayers[guid];
		if (!player || (c.readMs != 0 && now - c.readMs < maxAgeMs)) {
			return c;
		}
		c.readMs = now;
		s_ev.lbReads++;
		c.s.hasTorch = g_game().findItemOfType(player, kLbTorchId, true, -1) != nullptr;
		c.s.torchGiven = false;
		c.s.litMask = 0;
		c.litFound = false;
		if (s_ev.lbOcc == 0) {
			return c;
		}
		if (const auto v = player->kv()->scoped("lightbearer")->get("claim-torch"); v) {
			c.s.torchGiven = std::llround(v->getNumber()) == s_ev.lbOcc;
		}
		const auto v = player->kv()->scoped("lightbearer")->get("lit");
		if (v && std::holds_alternative<MapType>(v->getVariant())) {
			const auto &m = std::get<MapType>(v->getVariant());
			const auto io = m.find("occ");
			const auto im = m.find("mask");
			if (io != m.end() && io->second && std::llround(io->second->getNumber()) == s_ev.lbOcc) {
				c.litFound = true;
				c.s.litMask = static_cast<uint16_t>(im != m.end() && im->second ? std::llround(im->second->getNumber()) : 0);
			}
		}
		return c;
	}
	// Basins this bot goes to: a bot site whose level floor it meets, not given up this run.
	uint16_t lbReach(int32_t level, uint16_t skip) {
		uint16_t m = 0;
		for (uint8_t i = 1; i < LB_SITES; ++i) {
			if (level >= kLbSite[i].minLevel) {
				m = static_cast<uint16_t>(m | (1u << kLbSite[i].core));
			}
		}
		return static_cast<uint16_t>(m & ~skip);
	}
	uint8_t lbSiteOfCore(int32_t core) {
		for (uint8_t i = 1; i < LB_SITES; ++i) {
			if (kLbSite[i].core == core) {
				return i;
			}
		}
		return 0;
	}
	botevent::lightbearer::Next lbNext(botevent::lightbearer::State s, const Position &at, uint32_t townId, int32_t level, uint16_t skip) {
		s.reachMask = lbReach(level, skip);
		int32_t left[LB_BASINS], eta[LB_BASINS];
		const int64_t nowTs = static_cast<int64_t>(std::time(nullptr));
		for (int32_t i = 0; i < LB_BASINS; ++i) {
			left[i] = lbMinutesLeft(i, nowTs);
			eta[i] = -1;
		}
		// Trip estimate (markEtas' rule): ~0.4 s per tile, plus a boat/carpet ride from another town.
		for (uint8_t i = 1; i < LB_SITES; ++i) {
			const auto &site = kLbSite[i].site;
			const int32_t tiles = evCheb(at, toPos(site.stand));
			const bool here = site.region.contains(toPt(at)) || townId == site.townId;
			eta[kLbSite[i].core] = static_cast<int32_t>(botevent::virtualEtaMs(here ? tiles : std::min(tiles, 300), here ? 0 : 1) / 1000);
		}
		return botevent::lightbearer::next(s, left, eta);
	}
	uint8_t lbSiteFor(const botevent::lightbearer::Next &n) {
		return n.goal == botevent::LbGoal::BASIN ? lbSiteOfCore(n.basin) : 0;
	}
	std::string lbMaskStr(uint16_t m) {
		std::string out;
		for (int32_t i = 0; i < LB_BASINS; ++i) {
			if ((m >> i) & 1) {
				out += fmt::format("{}{}", out.empty() ? "" : ",", i + 1);
			}
		}
		return out.empty() ? std::string("-") : out;
	}
	std::string lbWorldStr(int64_t nowTs) {
		std::string mins;
		int32_t lowest = 180, lowestAt = 0;
		for (int32_t i = 0; i < LB_BASINS; ++i) {
			const int32_t l = lbMinutesLeft(i, nowTs);
			mins += fmt::format("{}{}:{}/{}", i ? "," : "", i + 1, l, s_ev.lbLightings[static_cast<size_t>(i)]);
			if (l < lowest) {
				lowest = l;
				lowestAt = i + 1;
			}
		}
		return fmt::format("seasonalKv={} calendarActive={} occ={} world={} worldOcc={} result={} lowest={}min@{} basins(minLeft/lightings)=[{}]", s_ev.lbKvFound ? 1 : 0,
		                   s_ev.lbKvActive ? 1 : 0, s_ev.lbOcc, s_ev.lbWorldFound ? 1 : 0, s_ev.lbWorldOcc, s_ev.lbResult, lowest, lowestAt, mins);
	}
	std::string lbClosedLoopStr() {
		uint64_t fails = 0;
		std::string fs;
		for (const auto &[k, n] : s_ev.lbFails) {
			fails += n;
			fs += fmt::format(" {}={}", k, n);
		}
		auto trips = s_ev.lbTripSec;
		std::sort(trips.begin(), trips.end());
		std::string by;
		for (uint8_t i = 1; i < LB_SITES; ++i) {
			by += fmt::format("{}{}={}", by.empty() ? "" : ",", kLbSite[i].core + 1, s_ev.lbByBasin[static_cast<size_t>(kLbSite[i].core)]);
		}
		return fmt::format("torches={} talks={} lit={} uses={} litOk={}% byBasin={} gos={} fails={}{} join done={} asleep={} tripSec p50={} max={} reads={}",
		                   s_ev.lbTorches, s_ev.lbTalks, s_ev.lbLights, s_ev.lbUses, (s_ev.lbLights + fails) ? s_ev.lbLights * 100 / (s_ev.lbLights + fails) : 100,
		                   by, s_ev.lbGos, fails, fs.empty() ? std::string() : " (" + fs.substr(1) + ")", s_ev.lbJoinDone, s_ev.lbJoinAsleep,
		                   trips.empty() ? 0 : trips[trips.size() / 2], trips.empty() ? 0 : trips.back(), s_ev.lbReads);
	}

	// ---- lure helpers ----------------------------------------------------------------------
	inline bool isGolem(const std::shared_ptr<Creature> &c) {
		return c && !c->isRemoved() && c->getHealth() > 0 && c->getMonster() && lower(c->getName()) == kGolemName;
	}
	// A tile a golem can walk, static map only (Tile::queryAdd's monster rules without creatures):
	// no protection zone, floor change, teleport or anything solid / path-blocking.
	bool golemWalkStatic(const Position &p) {
		const auto tile = g_game().map.getTile(p);
		if (!tile || !tile->getGround()) {
			return false;
		}
		return !tile->hasFlag(static_cast<uint32_t>(TILESTATE_PROTECTIONZONE | TILESTATE_FLOORCHANGE | TILESTATE_TELEPORT | TILESTATE_BLOCKSOLID
		                                               | TILESTATE_IMMOVABLEBLOCKSOLID | TILESTATE_BLOCKPATH | TILESTATE_NOFIELDBLOCKPATH
		                                               | TILESTATE_IMMOVABLENOFIELDBLOCKPATH));
	}
	// ...and no creature on it other than the ones named (the lure golem and the lurer itself).
	bool golemWalkNow(const Position &p, uint32_t ignoreA, uint32_t ignoreB) {
		if (!golemWalkStatic(p)) {
			return false;
		}
		const auto tile = g_game().map.getTile(p);
		if (const auto* cs = tile ? tile->getCreatures() : nullptr) {
			for (const auto &c : *cs) {
				if (c && !c->isInGhostMode() && c->getID() != ignoreA && c->getID() != ignoreB) {
					return false;
				}
			}
		}
		return true;
	}
	// v3 (#31): a fresh Cake Golem corpse (monster.corpse 12141) on or next to a tile: the golem
	// that vanished there was killed, not extracted (the extraction removes it without a corpse). An
	// older corpse nearby can only turn an extraction into a fail, never the other way round.
	constexpr uint16_t kGolemCorpse = 12141;
	bool golemCorpseNear(const Position &p) {
		for (int32_t dy = -1; dy <= 1; ++dy) {
			for (int32_t dx = -1; dx <= 1; ++dx) {
				const auto tile = g_game().map.getTile(static_cast<uint16_t>(p.x + dx), static_cast<uint16_t>(p.y + dy), p.z);
				if (tile && tile->getItemTypeCount(kGolemCorpse) > 0) {
					return true;
				}
			}
		}
		return false;
	}
	// The lurer's own tiles: golem-walkable (so never a protection zone, where the golem would drop
	// it as a target) and free of other creatures.
	bool lurerStand(const Position &p, uint32_t selfId, uint32_t golemId) {
		(void)golemId; // the golem's tile is taken by the golem itself
		return golemWalkNow(p, selfId, 0);
	}
	// v3 (#31): other players within 1 tile of a golem (as near as a lurer gets). The golem takes the
	// nearest creature, so such a golem is not a lure candidate unless it already hunts the lurer.
	int32_t lureCloserPlayers(const std::shared_ptr<Creature> &g, const std::shared_ptr<Player> &self) {
		int32_t n = 0;
		for (const auto &pl : Spectators().find<Player>(g->getPosition(), false, 1, 1, 1, 1)) {
			n += (pl && pl != self && !pl->isRemoved() && pl->getPosition().z == g->getPosition().z && !pl->isInGhostMode()) ? 1 : 0;
		}
		return n;
	}
	inline botevent::Box cityBox(size_t i) {
		auto b = kRaid[i].site.region;
		b.x0 -= 12;
		b.y0 -= 12;
		b.x1 += 12;
		b.y1 += 12;
		return b;
	}
	// The extraction tiles of a city: the authored pair if the map carries the aid there, else the
	// tiles with that aid within 10 of the baker. Checked once per engine load.
	void lureCheckMachine(size_t i) {
		auto &cl = s_cakeLure.city[i];
		if (cl.machineChecked) {
			return;
		}
		cl.machineChecked = true;
		auto hasAid = [&](const Position &p) {
			const auto tile = g_game().map.getTile(p);
			if (!tile) {
				return false;
			}
			if (const auto g = tile->getGround(); g && g->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID) == kMachine[i].aid) {
				return true;
			}
			if (const auto* items = tile->getItemList()) {
				for (const auto &it : *items) {
					if (it && it->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID) == kMachine[i].aid) {
						return true;
					}
				}
			}
			return false;
		};
		cl.machine.clear();
		for (const auto &p : kMachine[i].tiles) {
			if (hasAid(p)) {
				cl.machine.push_back(p);
			}
		}
		if (cl.machine.empty()) {
			const Position b = kRaid[i].baker;
			for (int32_t dy = -10; dy <= 10; ++dy) {
				for (int32_t dx = -10; dx <= 10; ++dx) {
					const Position p(static_cast<uint16_t>(b.x + dx), static_cast<uint16_t>(b.y + dy), b.z);
					if (hasAid(p)) {
						cl.machine.push_back(p);
					}
				}
			}
		}
		cl.machineFound = !cl.machine.empty();
		if (!cl.machineFound) {
			cl.machine.assign(std::begin(kMachine[i].tiles), std::end(kMachine[i].tiles)); // authored, unverified
		}
		int32_t walk = 0;
		for (const auto &p : cl.machine) {
			walk += golemWalkStatic(p) ? 1 : 0;
		}
		botlog::debug("[EVENT] lure machine city='{}' aid={} found={} tiles={} first=({},{},{}) golemWalkable={}", kRaid[i].site.name, kMachine[i].aid,
		                cl.machineFound ? 1 : 0, cl.machine.size(), cl.machine.front().x, cl.machine.front().y, cl.machine.front().z, walk);
	}
	const botevent::cake::Field &lureField(size_t i, int64_t now) {
		auto &cl = s_cakeLure.city[i];
		lureCheckMachine(i);
		if (cl.field.empty() || now - cl.fieldBuiltMs > LURE_FIELD_TTL_MS) {
			std::vector<botevent::Pt> goals;
			for (const auto &p : cl.machine) {
				goals.push_back(toPt(p));
			}
			cl.field = botevent::cake::buildField(cityBox(i), goals, [](botevent::Pt p) { return golemWalkStatic(toPos(p)); });
			cl.fieldBuiltMs = now;
			cl.fieldTiles = 0;
			for (const auto v : cl.field.d) {
				cl.fieldTiles += v != botevent::cake::FIELD_INF ? 1 : 0;
			}
			botlog::debug("[EVENT] lure field city='{}' box=({},{})-({},{}) reachable={} ms={}", kRaid[i].site.name, cl.field.box.x0, cl.field.box.y0,
			                cl.field.box.x1, cl.field.box.y1, cl.fieldTiles, OTSYS_TIME() - now);
		}
		return cl.field;
	}
	inline int32_t cityOf(const Position &p) {
		for (size_t i = 0; i < 5; ++i) {
			if (cityBox(i).contains(toPt(p))) {
				return static_cast<int32_t>(i);
			}
		}
		return -1;
	}

	// =========================================================================================
	// Orcsoberfest and Rise of Devovorga (#68): the strategy table (the core's own
	// positions: data-global/scripts/annual_events/orcsoberfest/orcsoberfest*.lua, devovorga.lua), the world adapter's cache and
	// the closed-loop counters.
	// =========================================================================================
	// The island: the tent teleport south of Thais (placed only inside the window with the island loaded) and
	// the pier teleport back. Bots hunt the western z7 surface (botnavsim: every patrol pair PASS 0 hops).
	const Position kOrTent(32360, 32296, 7);
	const Position kOrThaisLanding(32361, 32297, 7);
	const Position kOrArrival(33805, 31084, 7);
	const Position kOrPier(33794, 31088, 7);
	const Position kOrPierNear(33797, 31085, 7);
	constexpr uint16_t kOrTentItem = 1949;
	constexpr botevent::Box kOrIsland { 33740, 30980, 33920, 31145, 7, 7 };
	const botevent::Site kOrIslandSite { "Orcsoberfest Island", TOWN_THAIS, kOrIsland, 0, { 33797, 31085, 7 }, 4, 0, { 32361, 32297, 7 }, { 32360, 32296, 7 },
		                                 { 32361, 32297, 7 } };
	constexpr size_t OR_PATROL_N = 6;
	const Position kOrPatrol[OR_PATROL_N] = { Position(33780, 31086, 7), Position(33790, 31076, 7), Position(33770, 31075, 7),
		                                      Position(33765, 31066, 7), Position(33770, 31095, 7), Position(33797, 31085, 7) };
	// The Feeding Grounds (orcsoberfest_feeding.lua): the teleport north of the arrival opens the runtime-built
	// cave (z11/z12) for 10 Schnitzel Points (2 hours); its exit puts you back in front of it. The porker's sty
	// (orcsoberfest_porker.lua): the food is used on the porker from outside the fence.
	const Position kOrFeedEntry(33805, 31081, 7), kOrFeedOutside(33805, 31083, 7);
	const Position kOrCaveExit(33779, 31089, 11), kOrCaveArrive(33780, 31089, 11), kOrFeast(33822, 31107, 12);
	const Position kOrPorker(33873, 31103, 7), kOrPorkerFront(33869, 31103, 7), kOrIslandMid(33835, 31092, 7);
	constexpr uint16_t kOrPorkerItems[3] = { 32023, 32024, 32025 };
	constexpr botevent::Box kOrCave { 33758, 31005, 33904, 31135, 11, 12 };
	const botevent::Site kOrFeedSite { "Orcsoberfest Feeding Grounds", TOWN_THAIS, { 33740, 30980, 33920, 31145, 7, 12 }, 0, { 33805, 31083, 7 }, 2, 0,
		                               { 32361, 32297, 7 }, { 32360, 32296, 7 }, { 32361, 32297, 7 } };
	const Position kOrCavePatrol[OR_PATROL_N] = { Position(33785, 31086, 11), Position(33795, 31097, 11), Position(33815, 31097, 11),
		                                          Position(33828, 31090, 11), Position(33845, 31080, 11), Position(33792, 31075, 11) };
	// The island's game teleports and the cave's: tiles bot pathfinding routes around (Tile::setBotAvoidStepTiles),
	// so a bot walking past (or patrolling the cave) is never thrown into an attraction or out of the cave.
	const Position kOrAvoid[] = { kOrFeedEntry, Position(33858, 31084, 7), Position(33858, 31117, 7), Position(33861, 31115, 7), Position(33876, 31076, 7),
		                          kOrPier, kOrCaveExit, kOrFeast, Position(33830, 31100, 10) };
	// The Great Schnitzel Hunt (orcsoberfest_schnitzel.lua): the omnious cauldron lands on a free tile within 4
	// of one of these 17 spots (the official Orcsoberfest quest details); jumping in puts you in the z10 lair, its exit
	// teleport puts you south of the cauldron. Towns without their own temple go to the nearest one's.
	constexpr uint16_t kOrCauldron = 32042, kOrGrinder = 32093;
	constexpr botevent::Box kOrLair { 33830, 31090, 33842, 31100, 10, 10 };
	const Position kOrLairArrive(33836, 31099, 10), kOrLairExit(33830, 31100, 10);
	const Position kOrLairExitFront(33831, 31100, 10); // within stepOut's 3 tiles of the exit (botnavsim: 4 from the arrival)
	constexpr int32_t OR_TOWNS = 17;
	struct OrTown {
		const char* name;
		const char* townName; // the Crystal town the trip goes through
		Position spot;
		// botnavsim zroute temple -> spot (navsim/zroute_results.txt): every town has a way. Farmine (the temple is
		// on z11, the elevator to the surface is a lever ride the planner cannot plan, then two levitates) and
		// Venore (the planner's swamp leg at (32793,32169,7) is past A*'s node budget) go by an authored leg
		// (`leg`) that ends near the spot, then walk on to the cauldron (Site::legThenWalk; #85 routes).
		bool walk = true;
		uint32_t leg = 0;
		// The leg's own level floor: Farmine's levitates want level 12 (Levitate); a lower bot does not
		// go there (joinTownLevel=), as a player of that level could not either.
		int32_t minLevel = 0;
	};
	const OrTown kOrTowns[OR_TOWNS] = {
		{ "Ab'Dendriel", "Ab'Dendriel", Position(32605, 31721, 7) }, { "Ankrahmun", "Ankrahmun", Position(33220, 32753, 7) },
		{ "Carlin", "Carlin", Position(32269, 31659, 7) },           { "Cormaya", "Edron", Position(33331, 32034, 7) },
		{ "Darashia", "Darashia", Position(33246, 32345, 7) },       { "Edron", "Edron", Position(33275, 31711, 7) },
		{ "Farmine", "Farmine", Position(33098, 31501, 7), true, 2190, 12 }, { "Fibula", "Thais", Position(32197, 32376, 7) },
		{ "Issavi", "Issavi", Position(33901, 31592, 7) },           { "Kazordoon", "Kazordoon", Position(32683, 31907, 7) },
		{ "Liberty Bay", "Liberty Bay", Position(32255, 32725, 7) }, { "Port Hope", "Port Hope", Position(32593, 32830, 7) },
		{ "Rathleton", "Rathleton", Position(33567, 31951, 7) },     { "Svargrond", "Svargrond", Position(32090, 31247, 7) },
		{ "Thais", "Thais", Position(32241, 32292, 7) },             { "Venore", "Venore", Position(32745, 32182, 7), true, 2191 },
		{ "Yalahar", "Yalahar", Position(32833, 31164, 7) },
	};
	// Each town's run site; gate / gateFront / home follow the cauldron the scan found there (mutable: the
	// cauldron lands on the first free tile near the spot, eventOdWorldTick).
	std::array<botevent::Site, OR_TOWNS> s_orSchnSite {};
	// How long after the cauldron appears before bots "know" where it is: players learn it from the All Knowing
	// Sausages (100 festive points) or from each other; a bot has neither, so it waits this long (own default).
	constexpr int64_t OR_CAULDRON_KNOWN_MS = 10 * 60 * 1000;

	// Rise of Devovorga: the five incarnation portals (devovorga.lua INC). Soul (Plains of Havoc): the planner finds
	// the way from Thais over the z6 river bridge, but the plain behind it is a 400-tile same-floor leg past A*'s
	// node budget (botnavsim zroute FAIL leg=-1), so legs 2188/2189 carry the bot there and back (a player's walk,
	// every 20 tiles; #68 routes). Dark Knowledge (Folda) is reached by Nielson's boat from Carlin (legs 2184/2185).
	// Power (Edron): the walk from the town's south to the portal is 207 tiles on z7, past the same-floor leg budget
	// too (the planner detoured through a shovel hole and a rope; a bot on the food spot 33256,31840,5 failed
	// planScopedWalk), so leg 2192 carries it from 33244,31812,7; the way out is a walk.
	struct DevoInc {
		botevent::Site site; // gate = the portal, gateFront = its landing, region = the lair (+1 for the gate tile)
		Position spawn, gate, landing; // the incarnation's spawn, the lair's way out, where that way out puts you
		bool reachable;
		// Where bots wait for the respawn when that is not by the spawn: Phrodomo rises at the top of a 2-wide
		// corridor (botnavsim levelrooms chart), so waiting there blocked the only way back to the gate (#68 arm 1:
		// 13 exit_stuck, all in this lair); the room north of it holds a crowd. {} = by the spawn.
		Position wait {};
	};
	const DevoInc kDevoInc[5] = {
		{ { "Anmothra's lair (soul)", TOWN_THAIS, { 32630, 32301, 32645, 32314, 8, 8 }, 2188, { 32636, 32303, 8 }, 3, 2189, { 32629, 32329, 7 }, { 32628, 32329, 7 }, { 32629, 32329, 7 } },
		  Position(32637, 32307, 8), Position(32636, 32302, 8), Position(32629, 32329, 7), true },
		{ { "Irahsae's lair (fury)", TOWN_DARASHIA, { 32957, 32395, 32978, 32430, 8, 8 }, 0, { 32975, 32427, 8 }, 3, 0, { 32976, 32429, 7 }, { 32975, 32429, 7 }, { 32976, 32429, 7 } },
		  Position(32968, 32411, 8), Position(32975, 32428, 8), Position(32976, 32429, 7), true },
		{ { "Teneshpar's lair (dark knowledge)", TOWN_CARLIN, { 31932, 31528, 31960, 31562, 8, 8 }, 2184, { 31952, 31560, 8 }, 3, 2185, { 32235, 31675, 7 }, { 31964, 31582, 7 }, { 31965, 31582, 7 } },
		  Position(31947, 31541, 8), Position(31952, 31561, 8), Position(31965, 31582, 7), true },
		{ { "Chikhaton's lair (power)", TOWN_EDRON, { 33316, 31727, 33344, 31747, 8, 8 }, 2192, { 33339, 31729, 8 }, 3, 0, { 33325, 31741, 7 }, { 33326, 31741, 7 }, { 33325, 31741, 7 } },
		  Position(33328, 31738, 8), Position(33339, 31728, 8), Position(33325, 31741, 7), true },
		{ { "Phrodomo's lair (hatred)", TOWN_CARLIN, { 32145, 31819, 32157, 31847, 8, 8 }, 0, { 32149, 31845, 8 }, 3, 0, { 32169, 31829, 7 }, { 32168, 31829, 7 }, { 32169, 31829, 7 } },
		  Position(32151, 31832, 8), Position(32148, 31845, 8), Position(32169, 31829, 7), true, Position(32150, 31826, 8) },
	};
	// The reward rooms (devovorga.lua): while the world reward runs every portal takes an eligible character into
	// room A (the statue chest, level 20). #68 routes: the rooms are a chain (devo::Room, flood fill of world.otbm
	// z10): A -> Bn (the stone of insight) -> Bs (the level 20 backpack) -> C (the level 40 / 70 backpacks). A<->Bn
	// and Bn<->Bs are joined by map teleports 11554 / 11553 with NO destination: a player walks over them, but the
	// bot planner treats any teleport as a portal and paths round it, so the rooms looked closed ("teleport to
	// nowhere"). A bot steps onto such a tile and off it on the far side (FLAG_NOLIMIT, as every event step). Bs ->
	// C is the energy gate 10840 (rewardInner, level 40+, a scripted move to rewardC). Exits: A, Bs and C each
	// have one (REWARD_EXITS) -> Vengoth; Harlow's boat (leg 2186) takes you to Yalahar.
	constexpr botevent::Box kDevoRewardRoom { 32874, 31494, 32910, 31522, 10, 10 };
	const Position kDevoRewardA(32880, 31511, 10), kDevoStatue(32879, 31517, 10), kDevoRewardExit(32887, 31516, 10);
	const Position kDevoRewardExitFront(32886, 31516, 10); // within stepOut's 3 tiles of the exit (botnavsim: 9 from room A's landing)
	// The chests (devovorga.lua REWARD_CHESTS, the order of devo::CHEST) and each room's exit and its front tile.
	const Position kDevoChest[botevent::devo::CHESTS] = { kDevoStatue, Position(32891, 31499, 10), Position(32900, 31511, 10), Position(32905, 31497, 10),
		                                                  Position(32909, 31500, 10) };
	// Indexed by room; Bn has none (devo::exitRoom: back to A), its entry repeats A's.
	const Position kDevoRoomExit[4] = { kDevoRewardExit, kDevoRewardExit, Position(32894, 31515, 10), Position(32900, 31498, 10) };
	const Position kDevoRoomExitFront[4] = { kDevoRewardExitFront, kDevoRewardExitFront, Position(32895, 31515, 10), Position(32901, 31498, 10) };
	// The crossing between room k and room k+1: the tile, the tile before it on room k's side, the tile after it
	// on room k+1's side (for the gate: where the core puts you, devovorga.lua POS.rewardC).
	struct DevoCross {
		Position tile, low, high;
	};
	const DevoCross kDevoCross[3] = {
		{ Position(32885, 31503, 10), Position(32884, 31503, 10), Position(32886, 31503, 10) },
		{ Position(32896, 31508, 10), Position(32896, 31507, 10), Position(32896, 31509, 10) },
		{ Position(32903, 31510, 10), Position(32903, 31511, 10), Position(32903, 31499, 10) },
	};
	// The room of a tile (the boxes are disjoint over the rooms' floor when tried in this order; a crossing tile
	// itself counts as the room whose box holds it, or none).
	int32_t devoRoomOf(const Position &p) {
		using namespace botevent::devo;
		if (p.z != 10) {
			return ROOM_NONE;
		}
		const auto in = [&p](int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
			return p.x >= x0 && p.x <= x1 && p.y >= y0 && p.y <= y1;
		};
		if (in(32899, 31494, 32910, 31505)) {
			return ROOM_C;
		}
		if (in(32886, 31496, 32898, 31507)) {
			return ROOM_BN;
		}
		if (in(32894, 31509, 32904, 31520)) {
			return ROOM_BS;
		}
		if (in(32874, 31497, 32887, 31522)) {
			return ROOM_A;
		}
		return ROOM_NONE;
	}
	const Position kDevoHarlowDock(32858, 31549, 7);
	constexpr botevent::Box kDevoVengoth { 32835, 31440, 33010, 31600, 5, 10 };
	constexpr uint32_t DEVO_BACK_LEG = 2186;
	const int32_t kDevoRewardVia[3] = { 1, 3, 4 }; // the planner-walkable portals (fury, power, hatred)
	std::array<botevent::Site, 3> makeDevoRewardSites() {
		std::array<botevent::Site, 3> a {};
		for (size_t i = 0; i < 3; ++i) {
			const auto &inc = kDevoInc[kDevoRewardVia[i]];
			a[i] = inc.site;
			a[i].name = "Devovorga reward room";
			a[i].region = kDevoRewardRoom;
			a[i].stand = toPt(kDevoRewardA);
			a[i].arriveRadius = 3;
			a[i].legScriptId = 0;
			a[i].backScriptId = DEVO_BACK_LEG;
			a[i].home = toPt(kDevoHarlowDock);
		}
		return a;
	}
	const std::array<botevent::Site, 3> kDevoRewardSite = makeDevoRewardSites();

	// ---- The stages #121 skipped ("Orcsoberfest minigames, King Chuck's feast, Devovorga stages 1
	// and 3"): the island's minigames (#89 #87 #92 #95 #96), King Chuck's feast (#104), the girl and the stage-3 lair (#68).
	// The tiles are the core's own (orcsoberfest_whack/sausage/race/feast.lua P tables, devovorga.lua POS); the casks,
	// beams, rods and traps are read from the map at run time (eventOdWorldTick, odScanIslandGames / feast traps).
	// Whack the Orc: the entry teleport puts you on the lever platform; the lever (one game at a time) puts you in the field.
	const Position kWhLever(33854, 31112, 7), kWhEntry(33858, 31117, 7), kWhExit(33861, 31115, 7), kWhHammer(33849, 31105, 7);
	constexpr botevent::Box kWhField { 33848, 31102, 33860, 31110, 7, 7 }, kWhPlat { 33853, 31112, 33861, 31115, 7, 7 };
	constexpr uint16_t kWhOrc = 32041, kWhCat = 32040, kWhHammerId = 32013;
	// The Sausage Eating Contest: the room behind the entry teleport, five booths north of it (stand y 31073, plate y 31072).
	const Position kSaLever(33878, 31076, 7), kSaEntry(33876, 31076, 7), kSaExit(33887, 31078, 7);
	constexpr botevent::Box kSaRoom { 33878, 31076, 33886, 31078, 7, 7 }, kSaBooths { 33878, 31072, 33886, 31074, 7, 7 };
	// The Great Food Race: the z7 entrance -> the z10 lobby (lever, exit), the track east of it, the finish at x 33851.
	const Position kRcEntry(33858, 31084, 7), kRcLever(33766, 31079, 10), kRcExit(33770, 31084, 10);
	constexpr botevent::Box kRcLobby { 33761, 31075, 33773, 31084, 10, 10 }, kRcTrack { 33758, 31060, 33860, 31068, 10, 10 };
	constexpr int32_t RC_FINISH_X = 33851;
	constexpr uint16_t kRcFork = 31739;
	// Hammerschlagen (super casks, nailing beams) and bass fishing (the rods, Xaver's worms): scanned on the island.
	constexpr uint16_t kHmCaskFull[2] = { 31929, 32007 }, kHmBeam = 31958;
	constexpr uint16_t kFiWorm = 3492, kFiTiny = 32045, kFiSmall = 32044, kFiBass = 32043;
	// rod handles by kind (orcsoberfest_prizes.lua HANDLE): 1 simple (worm), 2 stout (tiny bass), 3 advanced (small bass)
	constexpr uint16_t kFiHandle[6] = { 32047, 32049, 32051, 32056, 32059, 32062 };
	constexpr uint8_t kFiHandleKind[6] = { 1, 2, 3, 1, 2, 3 };
	const Position kXaver(33830, 31082, 7);
	// King Chuck's feast (orcsoberfest_feast.lua P): the lever room (reached by the Feeding Grounds' z12 west teleport,
	// kOrFeast), the arena, the 2x2 cauldron, the barrel by the cook, the north-west casks the captured beers go to.
	const Position kFtLever(33766, 31110, 10), kFtLobbyExit(33768, 31118, 10), kFtArenaExit(33807, 31122, 10), kFtCauldron(33799, 31111, 10);
	const Position kFtBarrel(33792, 31120, 10), kFtWait(33802, 31116, 10), kFtCasksMid(33792, 31103, 10);
	constexpr botevent::Box kFtLobbyBox { 33759, 31105, 33775, 31119, 10, 10 }, kFtArena { 33788, 31100, 33811, 31125, 10, 10 };
	constexpr uint16_t kFtTrap = 31924, kFtTrapArmed = 31927, kFtTrapSprung = 31925;
	// Rise of Devovorga (devovorga.lua POS): the Vengoth energy gate -> the chamber; its west forcefield -> the gate's
	// landing; the girl by the cocoon in stage 1; everyone thrown up to the z9 cave above when the blooms are done (the
	// hole there drops back in). Harlow's boat from Yalahar (leg 2187 there, 2186 back).
	const Position kDvGate(32950, 31520, 7), kDvLanding(32949, 31520, 7), kDvChamber(32914, 31519, 10), kDvExit(32911, 31516, 10);
	const Position kDvExitFront(32913, 31517, 10), kDvGirl(32930, 31516, 10), kDvAbove(32945, 31513, 9), kDvHoleGuess(32943, 31514, 9);
	constexpr botevent::Box kDvChamberBox { 32911, 31509, 32936, 31530, 10, 10 };
	constexpr uint32_t DEVO_TO_LEG = 2187;
	// the island's minigames: the island site, plus the race's z10 lobby and track
	const botevent::Site kOrGamesSite { "Orcsoberfest minigames", TOWN_THAIS, { 33740, 30980, 33920, 31145, 7, 10 }, 0, { 33805, 31084, 7 }, 4, 0,
		                                { 32361, 32297, 7 }, { 32360, 32296, 7 }, { 32361, 32297, 7 } };
	// the feast: the Feeding Grounds' site (the cave is the way to the lever room)
	const botevent::Site kOrFeastSite { "King Chuck's feast", TOWN_THAIS, { 33740, 30980, 33920, 31145, 7, 12 }, 0, { 33805, 31083, 7 }, 2, 0,
		                                { 32361, 32297, 7 }, { 32360, 32296, 7 }, { 32361, 32297, 7 } };
	// Devovorga stages 1 and 3: Yalahar -> Harlow -> the Vengoth dock (leg 2187), a planner walk to the gate's landing
	// (botnavsim dock -> landing PASS, the reverse of leg 2186's walk); the gate step and the lair are the run's own.
	const botevent::Site kDevoLairSite { "Devovorga's lair (Vengoth)", TOWN_YALAHAR, { 32835, 31440, 33010, 31600, 5, 10 }, DEVO_TO_LEG, { 32949, 31520, 7 }, 3,
		                                 0, { 32858, 31549, 7 } };

	inline bool isOdEvent(EventId e) {
		return e == EventId::ORCS_ISLAND || e == EventId::ORCS_SCHNITZEL || e == EventId::ORCS_FEEDING || e == EventId::DEVO_INCARNATION
			|| e == EventId::DEVO_REWARD || e == EventId::ORCS_GAMES || e == EventId::ORCS_FEAST || e == EventId::DEVO_GIRL || e == EventId::DEVO_LAIR;
	}
	// Awake-only errands: the points, the food, the chest are the player's own (KV, the core's Actions); so are the
	// games, the feast, the greeting and the lair fight (a hibernated bot plays nothing).
	inline bool isOdAwakeOnly(EventId e) {
		return e == EventId::ORCS_SCHNITZEL || e == EventId::ORCS_FEEDING || e == EventId::DEVO_REWARD || e == EventId::ORCS_GAMES || e == EventId::ORCS_FEAST
			|| e == EventId::DEVO_GIRL || e == EventId::DEVO_LAIR;
	}

	struct OdWorld {
		int64_t nextMs = 0;
		// Orcsoberfest: the schedule (botcompat::eventView), the tent teleport, the cauldron
		bool orKvFound = false, orKvActive = false, tent = false;
		int32_t cauldron = -1; // kOrTowns index of the cauldron on the map (-1 = none)
		Position cauldronPos {};
		int64_t cauldronSinceMs = 0;
		int32_t islandLive = 0, orgersLive = 0;
		std::vector<Position> orgerPos; // the census' live Orgers (10 s): a feeding bot with none in view walks to the nearest on its floor
		int32_t orgersZ11 = 0, orgersZ12 = 0;
		uint64_t orgerSeeks = 0, holeDowns = 0, ladderUps = 0, floorFails = 0, pickNoRoom = 0, pushes = 0;
		// Rise of Devovorga: the schedule (events.xml `devovorga`) and the core's world state (KV `devovorga`/`world`)
		bool dvKvFound = false, dvKvActive = false, dvWorld = false, dvRumbled = false, dvS2done = false;
		int32_t dvStage = 0, dvResult = -1;
		int64_t dvOcc = 0, dvRewardUntil = 0;
		std::string dvSub;
		std::array<bool, 5> incAlive {};
		// closed-loop counters (totals since load)
		uint64_t grinds = 0, grindFails = 0, grinderPicks = 0, foodPicks = 0, feeds = 0, feedFails = 0, fatHits = 0;
		uint64_t caveEnters = 0, caveEnterFails = 0, stepOk = 0, stepFails = 0, pickFails = 0, chests = 0, chestFails = 0;
		std::array<uint64_t, 5> incJoin {}, incArrive {}, incKills {}, incEligible {};
		std::array<uint64_t, OR_TOWNS> schnJoin {}, schnArrive {}, schnStuck {};
		uint64_t islandKills = 0, orgerKills = 0, spawnKills = 0;
		uint64_t strandHome = 0, exitStuck = 0, joinAsleep = 0, joinUnknown = 0, joinPoor = 0, joinNoPortal = 0, joinNotEligible = 0, joinClaimed = 0, joinNoRoute = 0, joinLairsFull = 0;
		// #68 / #85 routes: the reward chests one by one, the reward rooms' crossings, a cauldron town above the bot's level
		std::array<uint64_t, 5> chestBy {}, chestFailBy {};
		uint64_t crossOk = 0, crossFails = 0, joinTownLevel = 0;
		std::map<std::string, uint64_t> fails;
		std::unordered_map<uint64_t, uint32_t> claims; // item tile -> guid of the bot fetching it
		// --- the skipped stages (#89 #87 #92 #95 #96 #104 #68 stage 1/3)
		int32_t dvWakes = 0;
		int64_t islandScanMs = 0;
		std::vector<Position> casks, beams, rods; // the island's super casks, nailing beams, rod handles (map scan)
		std::array<uint64_t, 5> gPick {}, gStart {}, gWin {}, gFail {}, gSkipReal {}; // per game (orcsgames::Game)
		uint64_t laneYields = 0, laneTakes = 0, laneViolations = 0, gamesDone = 0, gamePoints = 0;
		uint64_t whackHits = 0, whackCats = 0, sausageEats = 0, sausageFull = 0, raceFinish = 0, raceForks = 0, hammerSips = 0, hammerNails = 0;
		uint64_t fishCasts = 0, fishCatches = 0, wormsBought = 0, joinGamesCool = 0;
		uint64_t feastPulls = 0, feastStarts = 0, feastWon = 0, feastOther = 0, feastBusy = 0, stewFetch = 0, stewRight = 0, stewWrong = 0, trapsArmed = 0;
		uint64_t herdSteps = 0, barrelUses = 0, treasureHits = 0, thrownOut = 0, joinFeastCool = 0, joinFeastReal = 0, feastPoints = 0, beerDodges = 0;
		// the chasers' stages (feast::kiteStep): hastes cast, decisions spent on a lure spot, the core's hits as the
		// mirror counts them per feast (summed at each feast end), the feasts whose end was seen
		uint64_t feastHastes = 0, lureWaits = 0, feastHitsSeen = 0, feastEnds = 0, feastBestStage = 0, herdStuck = 0, slowKeeps = 0, kingFetches = 0, openRuns = 0, feastDecisions = 0, feastSlowDecisions = 0;
		int64_t feastGridMs = 0;
		int32_t feastHitsSeq = -1, feastCurHits = 0, feastCurStage = 0;
		bool feastTrace = false;
		uint64_t girlGreets = 0, girlCounted = 0, girlWoke = 0, gateSteps = 0, gateFails = 0;
		uint64_t lairEnters = 0, lairHoles = 0, lairThrown = 0, lairRetreats = 0, lairDeaths = 0, lairDodges = 0;
		std::array<uint64_t, 5> lairKills {}; // devo::LairFoe
		std::map<std::string, uint64_t> gameFails;
	};
	OdWorld s_od;
	std::vector<Position> s_furyAvoid; // the live Fury gate tile (crystal #88), merged with the Orcsoberfest tiles
	std::vector<Position> s_odAvoid;
	std::vector<Position> s_lcsAvoid; // #68: Last Creep Standing's eight teleporters while the stage map is loaded
	std::vector<Position> s_raidAvoid; // The pads of the warzones while a boss raid runs
	inline uint64_t odTileKey(const Position &p) {
		return (static_cast<uint64_t>(p.x) << 24) | (static_cast<uint64_t>(p.y) << 8) | p.z;
	}
	void applyBotAvoidTiles() {
		std::vector<Position> all = s_furyAvoid;
		all.insert(all.end(), s_odAvoid.begin(), s_odAvoid.end());
		all.insert(all.end(), s_lcsAvoid.begin(), s_lcsAvoid.end());
		all.insert(all.end(), s_raidAvoid.begin(), s_raidAvoid.end());
		Tile::setBotAvoidStepTiles(std::move(all));
	}
	bool tileHasItemId(const Position &pos, uint16_t id) {
		const auto tile = g_game().map.getTile(pos);
		if (!tile) {
			return false;
		}
		if (const auto* items = tile->getItemList()) {
			for (const auto &it : *items) {
				if (it && it->getID() == id) {
					return true;
				}
			}
		}
		return false;
	}
	std::shared_ptr<Item> tileItemIf(const Position &pos, bool (*pred)(uint16_t)) {
		const auto tile = g_game().map.getTile(pos);
		if (!tile) {
			return nullptr;
		}
		if (const auto* items = tile->getItemList()) {
			for (const auto &it : *items) {
				if (it && pred(it->getID())) {
					return it;
				}
			}
		}
		return nullptr;
	}
	bool isGrinderId(uint16_t id) {
		return id == kOrGrinder;
	}
	// The Feeding Grounds' two floors are joined only by 4 holes (z11) over 4 ladders (z12, item 1948). The cave is
	// built at run time (orcsoberfest_feeding.lua), so neither the planners nor the nav dump know them: a bot steps
	// into a hole and uses a ladder, as a player does. Arm both2: 60 min in, orgersLive=40 all on z12 (the Orgers
	// respawn never within 7 of a player, so the bots crowding z11 pushed them all downstairs).
	constexpr int OR_HOLES_N = 4;
	const Position kOrHoles[OR_HOLES_N] = { Position(33827, 31023, 11), Position(33840, 31031, 11), Position(33861, 31070, 11), Position(33836, 31083, 11) };
	bool isLadderId(uint16_t id) {
		return id == 1948;
	}
	// Orcsoberfest Island's Celebrating Orgers are pushable and immune, and two of their six spawns sit on the
	// sty's approach (33865,31099 / 33869,31099, radius 3): bot pathing treats them as blockers, so a bot could
	// stand boxed in there for minutes (arms orcs3 + orcs5: 2 + 2 feeding exit_stuck from (33861-33867,31098-31100),
	// 96 walk-fastfails on one tile; IMMUNE_SKIP site=blocker). A player pushes them aside: a bot that has not
	// moved for 3 s pushes each one next to it a tile on (away from itself first), at most once per 2 s.
	struct OrStill {
		Position at {};
		int64_t sinceMs = 0, pushMs = 0;
	};
	inline std::unordered_map<uint32_t, OrStill> s_orStill;
	int32_t orPushCelebrants(uint32_t guid, const std::shared_ptr<Player> &player, int64_t now, uint64_t &pushes) {
		const Position at = player->getPosition();
		auto &st = s_orStill[guid];
		if (st.at != at) {
			st.at = at;
			st.sinceMs = now;
			return 0;
		}
		if (now - st.sinceMs < 3000 || now - st.pushMs < 2000) {
			return 0;
		}
		st.pushMs = now;
		int32_t pushed = 0;
		for (int32_t dx = -1; dx <= 1; ++dx) {
			for (int32_t dy = -1; dy <= 1; ++dy) {
				if (dx == 0 && dy == 0) {
					continue;
				}
				const Position cp(static_cast<uint16_t>(at.x + dx), static_cast<uint16_t>(at.y + dy), at.z);
				const auto tile = g_game().map.getTile(cp);
				const auto* creatures = tile ? tile->getCreatures() : nullptr;
				if (!creatures) {
					continue;
				}
				std::shared_ptr<Monster> orger;
				for (const auto &c : *creatures) {
					if (const auto m = c ? c->getMonster() : nullptr; m && m->isPushable() && lower(m->getName()) == "celebrating orger") {
						orger = m;
						break;
					}
				}
				if (!orger) {
					continue;
				}
				// away from the bot first, then the other tiles next to it that are not next to the bot
				std::array<Position, 9> cand {};
				size_t n = 0;
				cand[n++] = Position(static_cast<uint16_t>(cp.x + dx), static_cast<uint16_t>(cp.y + dy), cp.z);
				for (int32_t ex = -1; ex <= 1; ++ex) {
					for (int32_t ey = -1; ey <= 1; ++ey) {
						const Position q(static_cast<uint16_t>(cp.x + ex), static_cast<uint16_t>(cp.y + ey), cp.z);
						if ((ex == 0 && ey == 0) || q == cand[0] || evCheb(q, at) <= 1) {
							continue;
						}
						if (n < cand.size()) {
							cand[n++] = q;
						}
					}
				}
				for (size_t i = 0; i < n; ++i) {
					const auto to = g_game().map.getTile(cand[i]);
					if (to && botPushTileOk(orger, cand[i]) && g_game().internalMoveCreature(orger, to, 0) == RETURNVALUE_NOERROR) { // shared filter
						pushed++;
						pushes++;
						break;
					}
				}
			}
		}
		if (pushed > 0) {
			st.sinceMs = now;
			botlog::debug("[EVENT] od push bot='{}' guid={} pushed={} at=({},{},{}) total={}", player->getName(), guid, pushed, at.x, at.y, at.z, pushes);
		}
		return pushed;
	}
	// The nearest floor link on the bot's floor: a hole on z11, a ladder on z12 (same x,y).
	Position orNearestLink(const Position &here) {
		Position best {};
		int32_t bestD = INT32_MAX;
		for (const auto &h : kOrHoles) {
			const Position p(h.x, h.y, here.z);
			if (evCheb(p, here) < bestD) {
				bestD = evCheb(p, here);
				best = p;
			}
		}
		return best;
	}
	bool isFoodId(uint16_t id) {
		return botevent::orcs::isFood(id);
	}
	bool isPorkerId(uint16_t id) {
		return id == kOrPorkerItems[0] || id == kOrPorkerItems[1] || id == kOrPorkerItems[2];
	}
	// A number from the player's KV (`scope` / optional `sub` / key); 0 when missing.
	double odKv(const std::shared_ptr<Player> &p, const char* scope, const char* sub, const char* key) {
		if (!p) {
			return 0.0;
		}
		auto kv = p->kv()->scoped(scope);
		if (sub) {
			kv = kv->scoped(sub);
		}
		const auto v = kv->get(key);
		return v ? v->getNumber() : 0.0;
	}
	inline int32_t odPoints(const std::shared_ptr<Player> &p) {
		return static_cast<int32_t>(std::llround(odKv(p, "orcsoberfest", "schnitzel", "points")));
	}
	inline int64_t odFeedAccessLeft(const std::shared_ptr<Player> &p) {
		return std::max<int64_t>(0, std::llround(odKv(p, "orcsoberfest", "feeding", "until")) - static_cast<int64_t>(std::time(nullptr)));
	}
	inline bool odDevoEligible(const std::shared_ptr<Player> &p) {
		return s_od.dvOcc != 0 && std::llround(odKv(p, "devovorga", nullptr, "eligible")) == s_od.dvOcc;
	}
	inline bool odStatueClaimed(const std::shared_ptr<Player> &p) {
		return s_od.dvOcc != 0 && std::llround(odKv(p, "devovorga", nullptr, "chest-statue")) == s_od.dvOcc;
	}
	// #68 routes: bit i = the core recorded chest devo::CHEST[i] for this occurrence (devovorga.lua claimChest).
	inline uint32_t odChestMask(const std::shared_ptr<Player> &p) {
		uint32_t m = 0;
		for (int32_t i = 0; s_od.dvOcc != 0 && i < botevent::devo::CHESTS; ++i) {
			const std::string key = std::string("chest-") + botevent::devo::CHEST[i].key;
			if (std::llround(odKv(p, "devovorga", nullptr, key.c_str())) == s_od.dvOcc) {
				m |= 1u << i;
			}
		}
		return m;
	}
	// Every chest this level may open is taken (the join's "nothing left" verdict).
	inline bool odChestsDone(const std::shared_ptr<Player> &p) {
		const int32_t none[botevent::devo::CHESTS] = {};
		return botevent::devo::nextChest(static_cast<int32_t>(p->getLevel()), odChestMask(p), none, botevent::devo::ROOM_A) < 0;
	}
	inline bool odPortalsOpen() {
		return s_od.dvKvActive && botevent::devo::portalsOpen(s_od.dvStage, s_od.dvRumbled, s_od.dvS2done, s_od.dvSub, s_od.dvResult);
	}
	inline bool odRewardOpen() {
		return s_od.dvResult == 1 && static_cast<int64_t>(std::time(nullptr)) < s_od.dvRewardUntil;
	}
	// The owner's lane rule: the real players (not a bot, not a GM / god, not in ghost mode) inside `b`; `who` gets
	// one of their names for the log.
	int32_t odRealIn(const botevent::Box &b, std::string* who = nullptr) {
		const Position c(static_cast<uint16_t>((b.x0 + b.x1) / 2), static_cast<uint16_t>((b.y0 + b.y1) / 2), static_cast<uint8_t>(b.z0));
		const int32_t rx = (b.x1 - b.x0) / 2 + 1, ry = (b.y1 - b.y0) / 2 + 1;
		int32_t n = 0;
		for (const auto &cr : Spectators().find<Player>(c, false, rx, rx, ry, ry)) {
			const auto p = cr ? cr->getPlayer() : nullptr;
			if (!p || p->isRemoved() || p->isBotPlayer() || p->isAccessPlayer() || p->isInGhostMode() || !b.contains(toPt(p->getPosition()))) {
				continue;
			}
			n++;
			if (who) {
				*who = p->getName();
			}
		}
		return n;
	}
	inline botevent::Box odAround(const Position &p, int32_t r) {
		return { p.x - r, p.y - r, p.x + r, p.y + r, p.z, p.z };
	}
	// The island's game items (casks, beams, rod handles), one scan of the island's z7 box; the tiles are the map's
	// (✶ LuN's overlay), so a moved map needs no code change. ~30k tiles, once per island load (and every 10 min).
	void odScanIslandGames(int64_t nowMs) {
		s_od.islandScanMs = nowMs;
		s_od.casks.clear();
		s_od.beams.clear();
		s_od.rods.clear();
		for (int32_t x = kOrIsland.x0; x <= kOrIsland.x1; ++x) {
			for (int32_t y = kOrIsland.y0; y <= kOrIsland.y1; ++y) {
				const Position p(static_cast<uint16_t>(x), static_cast<uint16_t>(y), 7);
				const auto tile = g_game().map.getTile(p);
				const auto* items = tile ? tile->getItemList() : nullptr;
				if (!items) {
					continue;
				}
				for (const auto &it : *items) {
					const uint16_t id = it ? it->getID() : 0;
					if (id == kHmCaskFull[0] || id == kHmCaskFull[1] || id == 31957 || id == 32008) {
						s_od.casks.push_back(p);
					} else if (id == kHmBeam || id == 31959) {
						s_od.beams.push_back(p);
					} else if (std::ranges::find(kFiHandle, id) != std::end(kFiHandle) || (id >= 32052 && id <= 32054) || id == 32057 || id == 32060 || id == 32063) {
						s_od.rods.push_back(p);
					}
				}
			}
		}
		botlog::debug("[EVENT] orcsoberfest games scan casks={} beams={} rods={} ms={}", s_od.casks.size(), s_od.beams.size(), s_od.rods.size(), OTSYS_TIME() - nowMs);
	}
	// King Chuck's feast as the core mirrors it for bots (orcsoberfest_feast.lua mirrorForBots, world KV
	// `orcsoberfest`/`feastbot`: on, stage, kind, the cook's wish and its heap's tile). Read at most once a second.
	struct FeastView {
		bool on = false;
		int32_t seq = 0, stage = 0;
		botevent::feast::Kind kind = botevent::feast::Kind::NONE;
		uint16_t wish = 0;
		int32_t hits = 0; // the participants' elemental + angry-king hits this feast (the mirror's `hits`)
		Position pile {};
		int64_t readMs = 0;
	};
	FeastView s_feast;
	const FeastView &odFeast(int64_t nowMs) {
		if (nowMs - s_feast.readMs < 1000) {
			return s_feast;
		}
		s_feast = {};
		s_feast.readMs = nowMs;
		const auto tallyEnd = [] {
			if (s_od.feastHitsSeq < 0) {
				return;
			}
			s_od.feastEnds++;
			s_od.feastHitsSeen += static_cast<uint64_t>(std::max(0, s_od.feastCurHits));
			s_od.feastBestStage = std::max<uint64_t>(s_od.feastBestStage, static_cast<uint64_t>(std::max(0, s_od.feastCurStage)));
			botlog::debug("[EVENT] feast tally seq={} hits={} stage={} feasts={} hitsPerFeast={:.1f}", s_od.feastHitsSeq, s_od.feastCurHits, s_od.feastCurStage, s_od.feastEnds,
			                static_cast<double>(s_od.feastHitsSeen) / static_cast<double>(s_od.feastEnds));
			s_od.feastHitsSeq = -1;
		};
		const auto v = g_kv().scoped("orcsoberfest")->get("feastbot");
		if (!v || !std::holds_alternative<MapType>(v->getVariant())) {
			tallyEnd();
			return s_feast;
		}
		const auto &m = std::get<MapType>(v->getVariant());
		const auto num = [&m](const std::string &k) -> int64_t {
			const auto it = m.find(k);
			return it != m.end() && it->second && !std::holds_alternative<StringType>(it->second->getVariant()) && !std::holds_alternative<BooleanType>(it->second->getVariant())
				? std::llround(it->second->getNumber())
				: 0;
		};
		const auto on = m.find("on");
		s_feast.on = on != m.end() && on->second && std::holds_alternative<BooleanType>(on->second->getVariant()) && on->second->get<BooleanType>();
		s_feast.seq = static_cast<int32_t>(num("seq"));
		s_feast.stage = static_cast<int32_t>(num("stage"));
		const auto k = m.find("kind");
		s_feast.kind = botevent::feast::kindFrom(k != m.end() && k->second && std::holds_alternative<StringType>(k->second->getVariant()) ? k->second->get<StringType>() : std::string());
		s_feast.wish = static_cast<uint16_t>(num("wish"));
		s_feast.hits = static_cast<int32_t>(num("hits"));
		// one feast's tally once it is over (the mirror resets): the closed-loop hitsPerFeast / bestStage
		if (s_feast.on) {
			s_od.feastHitsSeq = s_feast.seq;
			s_od.feastCurHits = s_feast.hits;
			s_od.feastCurStage = s_feast.stage;
		} else {
			tallyEnd();
		}
		s_feast.pile = Position(static_cast<uint16_t>(num("pileX")), static_cast<uint16_t>(num("pileY")), static_cast<uint8_t>(num("pileZ")));
		s_feast.readMs = nowMs;
		return s_feast;
	}
	// The feast's cooldown for a player as the lever reads it (cooldownOf: 3 feasts in 20 h, else 1 h since the last).
	int64_t odFeastCooldown(const std::shared_ptr<Player> &p) {
		const int64_t now = static_cast<int64_t>(std::time(nullptr));
		const int64_t n = std::llround(odKv(p, "orcsoberfest", "feast", "count"));
		const int64_t last = std::llround(odKv(p, "orcsoberfest", "feast", "last"));
		if (n >= 3 && now - last < 20 * 3600) {
			return last + 20 * 3600 - now;
		}
		return std::max<int64_t>(0, last + 3600 - now);
	}
	// A game's own cooldown left for a player (orcsoberfest_<game>.lua: player KV orcsoberfest.<game>.cooldown).
	int64_t odGameCooldown(const std::shared_ptr<Player> &p, botevent::orcsgames::Game g) {
		using G = botevent::orcsgames::Game;
		const char* sub = g == G::HAMMER ? "hammer" : g == G::WHACK ? "whack" : g == G::SAUSAGE ? "sausage" : g == G::RACE ? "race" : nullptr;
		if (!sub) {
			return 0;
		}
		return std::max<int64_t>(0, std::llround(odKv(p, "orcsoberfest", sub, "cooldown")) - static_cast<int64_t>(std::time(nullptr)));
	}
	inline int64_t odFestive(const std::shared_ptr<Player> &p) {
		return std::llround(odKv(p, "orcsoberfest", nullptr, "points"));
	}
	// The nearest tile in `list` on the bot's floor no other bot uses and no real player stands within `realR` of; the
	// item test `ok` must pass (a full cask, a free rod ...).
	Position odNearestFree(const std::vector<Position> &list, const Position &here, uint32_t guid, int32_t realR, bool (*ok)(const Position &)) {
		Position best {};
		int32_t bestD = INT32_MAX;
		for (const auto &p : list) {
			if (p.z != here.z || evCheb(p, here) >= bestD || !ok(p)) {
				continue;
			}
			const auto cl = s_od.claims.find(odTileKey(p));
			if (cl != s_od.claims.end() && cl->second != guid) {
				continue;
			}
			if (odRealIn(odAround(p, realR)) > 0) {
				continue;
			}
			best = p;
			bestD = evCheb(p, here);
		}
		return best;
	}
	bool odCaskFull(const Position &p) {
		return tileHasItemId(p, kHmCaskFull[0]) || tileHasItemId(p, kHmCaskFull[1]);
	}
	bool odBeamUp(const Position &p) {
		return tileHasItemId(p, kHmBeam);
	}
	std::shared_ptr<Item> odItemOf(const Position &p, std::initializer_list<uint16_t> ids) {
		const auto tile = g_game().map.getTile(p);
		const auto* items = tile ? tile->getItemList() : nullptr;
		if (!items) {
			return nullptr;
		}
		for (const auto &it : *items) {
			if (it && std::ranges::find(ids, it->getID()) != ids.end()) {
				return it;
			}
		}
		return nullptr;
	}
	// A free rod handle of `kind` (1..3) on the tile, nullptr = none (a cloth twin = busy for 15 s).
	std::shared_ptr<Item> odRodHandle(const Position &p, uint8_t kind) {
		const auto tile = g_game().map.getTile(p);
		const auto* items = tile ? tile->getItemList() : nullptr;
		if (!items) {
			return nullptr;
		}
		for (const auto &it : *items) {
			for (size_t i = 0; i < 6; ++i) {
				if (it && it->getID() == kFiHandle[i] && (kind == 0 || kFiHandleKind[i] == kind)) {
					return it;
				}
			}
		}
		return nullptr;
	}
	// A floor-change-down tile (a hole) within r of `c` on its floor: the z9 cave's way back into the chamber.
	Position odHoleNear(const Position &c, int32_t r) {
		Position best {};
		int32_t bestD = INT32_MAX;
		for (int32_t dx = -r; dx <= r; ++dx) {
			for (int32_t dy = -r; dy <= r; ++dy) {
				const Position p(static_cast<uint16_t>(c.x + dx), static_cast<uint16_t>(c.y + dy), c.z);
				const auto tile = g_game().map.getTile(p);
				if (tile && tile->hasFlag(TILESTATE_FLOORCHANGE_DOWN) && std::max(std::abs(dx), std::abs(dy)) < bestD) {
					best = p;
					bestD = std::max(std::abs(dx), std::abs(dy));
				}
			}
		}
		return best;
	}
	std::string odLoopStr(EventId e) {
		std::string fs;
		for (const auto &[k, n] : s_od.fails) {
			fs += fmt::format(" {}={}", k, n);
		}
		const auto pct = [](uint64_t ok, uint64_t bad) {
			return (ok + bad) ? ok * 100 / (ok + bad) : 100;
		};
		if (e == EventId::ORCS_SCHNITZEL) {
			std::string towns;
			for (int32_t i = 0; i < OR_TOWNS; ++i) {
				if (s_od.schnJoin[i] != 0) {
					towns += fmt::format(" {}:{}/{}/{}", kOrTowns[i].name, s_od.schnJoin[i], s_od.schnArrive[i], s_od.schnStuck[i]);
				}
			}
			return fmt::format("cauldron={} '{}' knownSec={} grinds={} grindFails={} grindOk={}% grinderPicks={} spawnKills={} pickFails={} joinUnknown={} "
			                   "joinAsleep={} joinNoRoute={} joinTownLevel={} towns(join/arrive/stuck)=({})",
			                   s_od.cauldron, s_od.cauldron >= 0 ? kOrTowns[s_od.cauldron].name : "-",
			                   s_od.cauldronSinceMs ? (OTSYS_TIME() - s_od.cauldronSinceMs) / 1000 : -1, s_od.grinds, s_od.grindFails,
			                   pct(s_od.grinds, s_od.grindFails), s_od.grinderPicks, s_od.spawnKills, s_od.pickFails, s_od.joinUnknown, s_od.joinAsleep, s_od.joinNoRoute,
			                   s_od.joinTownLevel, towns.empty() ? std::string() : towns.substr(1));
		}
		if (e == EventId::ORCS_FEEDING) {
			return fmt::format("caveEnters={} caveEnterFails={} enterOk={}% orgerKills={} foodPicks={} feeds={} feedFails={} feedOk={}% fatHits={} joinPoor={} "
			                   "orgersLive={} (z11={} z12={}) orgerSeeks={} holeDowns={} ladderUps={} floorFails={} pickNoRoom={} pushes={}",
			                   s_od.caveEnters, s_od.caveEnterFails, pct(s_od.caveEnters, s_od.caveEnterFails), s_od.orgerKills, s_od.foodPicks, s_od.feeds,
			                   s_od.feedFails, pct(s_od.feeds, s_od.feedFails), s_od.fatHits, s_od.joinPoor, s_od.orgersLive, s_od.orgersZ11, s_od.orgersZ12, s_od.orgerSeeks,
			                   s_od.holeDowns, s_od.ladderUps, s_od.floorFails, s_od.pickNoRoom, s_od.pushes);
		}
		if (e == EventId::DEVO_INCARNATION) {
			// #68 routes: soul first (legs 2188/2189); the four after it as before.
			return fmt::format("join={},{},{},{},{} arrive={},{},{},{},{} kills={},{},{},{},{} eligibleRuns={} joinNoPortal={} joinLairsFull={} alive={}{}{}{}{} "
			                   "(soul,fury,knowledge,power,hatred)",
			                   s_od.incJoin[0], s_od.incJoin[1], s_od.incJoin[2], s_od.incJoin[3], s_od.incJoin[4], s_od.incArrive[0], s_od.incArrive[1],
			                   s_od.incArrive[2], s_od.incArrive[3], s_od.incArrive[4], s_od.incKills[0], s_od.incKills[1], s_od.incKills[2], s_od.incKills[3],
			                   s_od.incKills[4], s_od.incEligible[0] + s_od.incEligible[1] + s_od.incEligible[2] + s_od.incEligible[3] + s_od.incEligible[4],
			                   s_od.joinNoPortal, s_od.joinLairsFull, s_od.incAlive[0] ? 1 : 0, s_od.incAlive[1] ? 1 : 0, s_od.incAlive[2] ? 1 : 0,
			                   s_od.incAlive[3] ? 1 : 0, s_od.incAlive[4] ? 1 : 0);
		}
		if (e == EventId::ORCS_GAMES) {
			// closed loop: laneViolations must stay 0 (a bot pulled a lane a real player had); winOk per game >= 50%
			std::string gs;
			for (size_t i = 0; i < botevent::orcsgames::GAMES; ++i) {
				gs += fmt::format(" {}:{}/{}/{}/{}/{}", botevent::orcsgames::gameName(static_cast<botevent::orcsgames::Game>(i)), s_od.gPick[i], s_od.gStart[i], s_od.gWin[i],
				                  s_od.gFail[i], s_od.gSkipReal[i]);
			}
			std::string gf;
			for (const auto &[k, n] : s_od.gameFails) {
				gf += fmt::format(" {}={}", k, n);
			}
			return fmt::format("games(pick/start/win/fail/skipReal)=({}) laneTakes={} laneYields={} laneViolations={} gamesDone={} points={} whackHits={} "
			                   "sausageEats={} sausageFull={} raceFinish={} raceForks={} hammerSips={} hammerNails={} fishCasts={} fishCatches={} worms={} "
			                   "joinCool={} casks={} beams={} rods={} gameFails=({})",
			                   gs.substr(1), s_od.laneTakes, s_od.laneYields, s_od.laneViolations, s_od.gamesDone, s_od.gamePoints, s_od.whackHits, s_od.sausageEats,
			                   s_od.sausageFull, s_od.raceFinish, s_od.raceForks, s_od.hammerSips, s_od.hammerNails, s_od.fishCasts, s_od.fishCatches, s_od.wormsBought,
			                   s_od.joinGamesCool, s_od.casks.size(), s_od.beams.size(), s_od.rods.size(), gf.empty() ? std::string() : gf.substr(1));
		}
		if (e == EventId::ORCS_FEAST) {
			// closed loop: laneViolations 0; feastWon / feastStarts >= 50% once >= 4 feasts ran
			// closed loop (#feast-wins): hitsPerFeast <= 6 (two 60 s penalties; a1-a4: 24), bestStage 11 seen, herdStuck <= 10 a feast;
			// slowDec (decision gaps > 450 ms in a round) <= 5 % of decisions
			odFeast(OTSYS_TIME()); // the tally of a feast that ended with every bot gone (nobody else reads the mirror then)
			return fmt::format("pulls={} starts={} won={} other={} busy={} stewFetch={} stewRight={} stewWrong={} trapsArmed={} herdSteps={} barrel={} treasureHits={} "
			                   "thrownOut={} beerDodges={} points={} joinCool={} joinReal={} laneViolations={} hastes={} lureWaits={} feastEnds={} hits={} hitsPerFeast={:.1f} "
			                   "bestStage={} herdStuck={} slowKeeps={} kingFetches={} openRuns={} decisions={} slowDec={}",
			                   s_od.feastPulls, s_od.feastStarts, s_od.feastWon, s_od.feastOther, s_od.feastBusy, s_od.stewFetch, s_od.stewRight, s_od.stewWrong,
			                   s_od.trapsArmed, s_od.herdSteps, s_od.barrelUses, s_od.treasureHits, s_od.thrownOut, s_od.beerDodges, s_od.feastPoints, s_od.joinFeastCool,
			                   s_od.joinFeastReal, s_od.laneViolations, s_od.feastHastes, s_od.lureWaits, s_od.feastEnds, s_od.feastHitsSeen,
			                   s_od.feastEnds > 0 ? static_cast<double>(s_od.feastHitsSeen) / static_cast<double>(s_od.feastEnds) : 0.0, s_od.feastBestStage, s_od.herdStuck, s_od.slowKeeps, s_od.kingFetches, s_od.openRuns,
			                   s_od.feastDecisions, s_od.feastSlowDecisions);
		}
		if (e == EventId::DEVO_GIRL) {
			// closed loop: counted / greets >= 50% (the core counts one greeting per 60 s); gateFails / gateSteps <= 10%
			return fmt::format("greets={} counted={} countOk={}% wakes={} gateSteps={} gateFails={} gateOk={}%", s_od.girlGreets, s_od.girlCounted,
			                   pct(s_od.girlCounted, s_od.girlGreets - std::min(s_od.girlGreets, s_od.girlCounted)), s_od.dvWakes, s_od.gateSteps, s_od.gateFails,
			                   pct(s_od.gateSteps, s_od.gateFails));
		}
		if (e == EventId::DEVO_LAIR) {
			// closed loop: deaths / enters <= 20%; every kill of a bloom by a melee bot is a rule break (never: lairRule)
			return fmt::format("enters={} holes={} retreats={} deaths={} dodges={} kills(bloom/spawn/cocoon/devovorga)={}/{}/{}/{} stage={} sub='{}'", s_od.lairEnters,
			                   s_od.lairHoles, s_od.lairRetreats, s_od.lairDeaths, s_od.lairDodges, s_od.lairKills[1], s_od.lairKills[2], s_od.lairKills[3], s_od.lairKills[4],
			                   s_od.dvStage, s_od.dvSub);
		}
		if (e == EventId::DEVO_REWARD) {
			// #68 routes: per chest (statue,insight,bp20,bp40,bp70) taken/given up, and the room crossings (the
			// destination-less teleports and the level-40 gate). Thresholds: crossOk >= 95 %, each chest's ok >= 80 %.
			std::string per;
			for (int32_t i = 0; i < botevent::devo::CHESTS; ++i) {
				per += fmt::format("{}{}:{}/{}", i ? " " : "", botevent::devo::CHEST[i].key, s_od.chestBy[static_cast<size_t>(i)], s_od.chestFailBy[static_cast<size_t>(i)]);
			}
			return fmt::format("chests={} chestFails={} chestOk={}% byChest(ok/fail)=({}) crossOk={} crossFails={} crossPct={}% joinNotEligible={} joinClaimed={} joinAsleep={}",
			                   s_od.chests, s_od.chestFails, pct(s_od.chests, s_od.chestFails), per, s_od.crossOk, s_od.crossFails, pct(s_od.crossOk, s_od.crossFails),
			                   s_od.joinNotEligible, s_od.joinClaimed, s_od.joinAsleep);
		}
		return fmt::format("islandLive={} islandKills={} stepOk={} stepFails={} strandHome={} exitStuck={} fails=({})", s_od.islandLive, s_od.islandKills,
		                   s_od.stepOk, s_od.stepFails, s_od.strandHome, s_od.exitStuck, fs.empty() ? std::string() : fs.substr(1));
	}



	// =========================================================================================
	// Last Creep Standing: the core's own positions (data-global/scripts/annual_events/
	// last_creep_standing/last_creep_standing.lua; the stage is data-global/world/annual_events/last_creep_standing/stage.otbm), the world
	// adapter's cache and the closed-loop counters. Casper's room (z9) under the
	// stairs north of Darashia, his carpet, Kurik's stage (z11) the round teleports onto, the eight side rooms behind
	// the teleporters, the reward room (z10). The white start floor is read from the loaded map (ground 409 under the
	// bot). Nimmersatt's Lair and A Pirate's Death are disabled (owner, 2026-12-16: their maps): no engine half.
	// =========================================================================================
	constexpr botevent::Box kLcsCarpet { 33258, 32359, 33264, 32365, 9, 9 };
	constexpr botevent::Box kLcsStage { 33241, 32338, 33281, 32378, 11, 11 };
	constexpr botevent::Box kLcsReward { 33256, 32356, 33264, 32368, 10, 10 };
	constexpr botevent::Box kLcsCasperRoom { 33250, 32350, 33272, 32370, 9, 9 };
	const Position kLcsCasper(33261, 32364, 9), kLcsCenter(33261, 32358, 11), kLcsKick(33256, 32361, 9);
	constexpr uint16_t kLcsWand = 12251, kLcsWhite = 409;
	// last_creep_standing.lua GATE_DATA in compass order (botevent::lcs::DIRS): the teleporter and its side room.
	const Position kLcsGate[8] = { Position(33261, 32348, 11), Position(33270, 32349, 11), Position(33271, 32358, 11), Position(33270, 32367, 11),
		                           Position(33261, 32368, 11), Position(33252, 32367, 11), Position(33251, 32358, 11), Position(33252, 32349, 11) };
	constexpr botevent::Box kLcsRoom[8] = { { 33258, 32339, 33264, 32345, 11, 11 }, { 33273, 32340, 33279, 32346, 11, 11 }, { 33274, 32355, 33280, 32361, 11, 11 },
		                                    { 33273, 32370, 33279, 32376, 11, 11 }, { 33258, 32371, 33264, 32377, 11, 11 }, { 33243, 32370, 33249, 32376, 11, 11 },
		                                    { 33242, 32355, 33248, 32361, 11, 11 }, { 33243, 32340, 33249, 32346, 11, 11 } };
	// The site: the carpet; the way home is the walk back to Darashia's temple.
	const botevent::Site kLcsSite { "Last Creep Standing", TOWN_DARASHIA, { 33240, 32336, 33282, 32380, 9, 11 }, 0, { 33261, 32362, 9 }, 3, 0,
		                            { 33213, 32454, 1 }, {}, {} };

	struct LcsWorld {
		int64_t nextMs = 0;
		// the scheduler's window, the core's world (KV last_creep_standing/world; nextTs / roundOn written by the round's
		// schedule), Casper, the stage map
		bool kvFound = false, kvActive = false, world = false, roundOn = false, casper = false, built = false;
		int64_t nextTs = 0;
		int32_t wins = 0, held = 0, result = -1;
		// closed-loop counters (totals since load)
		uint64_t talks = 0, wandsGot = 0, wands = 0, wandFails = 0, gatesOk = 0, gateFails = 0, roundsJoined = 0, roundsWon = 0, roundsOut = 0;
		uint64_t missedRound = 0, joinLate = 0, joinAsleep = 0, strandHome = 0, exitStuck = 0, puddlesSpared = 0;
		std::map<std::string, uint64_t> fails;
	};
	LcsWorld s_lcs;
	inline uint64_t lcsPct(uint64_t ok, uint64_t bad) {
		return (ok + bad) ? ok * 100 / (ok + bad) : 100;
	}
	inline int32_t lcsRoomOf(const Position &p) {
		for (int32_t i = 0; i < 8; ++i) {
			if (kLcsRoom[i].contains(toPt(p))) {
				return i;
			}
		}
		return -1;
	}
	// The round is open to a join: announced (15 min before) and not started, or running.
	inline bool lcsWindowOpen() {
		const int64_t t = static_cast<int64_t>(std::time(nullptr));
		return s_lcs.roundOn || (s_lcs.nextTs > 0 && t >= s_lcs.nextTs - botevent::lcs::ANNOUNCE_S && t <= s_lcs.nextTs + 5);
	}
	std::string lcsLoopStr() {
		std::string fs;
		for (const auto &[k, n] : s_lcs.fails) {
			fs += fmt::format(" {}={}", k, n);
		}
		return fmt::format("roundOn={} nextIn={}s wins={}/{} result={} casper={} built={} talks={} wandsGot={} wands={} wandFails={} gatesOk={} gateFails={} "
		                   "gateOk={}% roundsJoined={} won={} out={} missedRound={} joinLate={} joinAsleep={} strandHome={} exitStuck={} puddlesSpared={} fails=({})",
		                   s_lcs.roundOn ? 1 : 0, s_lcs.nextTs ? s_lcs.nextTs - static_cast<int64_t>(std::time(nullptr)) : -1, s_lcs.wins, s_lcs.held, s_lcs.result,
		                   s_lcs.casper ? 1 : 0, s_lcs.built ? 1 : 0, s_lcs.talks, s_lcs.wandsGot, s_lcs.wands, s_lcs.wandFails, s_lcs.gatesOk, s_lcs.gateFails,
		                   lcsPct(s_lcs.gatesOk, s_lcs.gateFails), s_lcs.roundsJoined, s_lcs.roundsWon, s_lcs.roundsOut, s_lcs.missedRound, s_lcs.joinLate,
		                   s_lcs.joinAsleep, s_lcs.strandHome, s_lcs.exitStuck, s_lcs.puddlesSpared, fs.empty() ? std::string() : fs.substr(1));
	}
	// The stage's ground under a tile (the white start floor 409), Casper near his place, the real players on his carpet.
	uint16_t lcsGroundId(const Position &p) {
		const auto tile = g_game().map.getTile(p);
		const auto g = tile ? tile->getGround() : nullptr;
		return g ? g->getID() : 0;
	}
	std::shared_ptr<Npc> lcsCasperNpc() {
		for (const auto &cr : Spectators().find<Npc>(kLcsCasper, false, 6, 6, 6, 6)) {
			if (cr && !cr->isRemoved() && lower(cr->getName()) == "casper") {
				return cr->getNpc();
			}
		}
		return nullptr;
	}
	int32_t lcsRealOnCarpet() {
		int32_t n = 0;
		for (const auto &cr : Spectators().find<Player>(Position(33261, 32362, 9), false, 4, 4, 4, 4)) {
			const auto p = cr ? cr->getPlayer() : nullptr;
			n += p && !p->isRemoved() && !p->isBotPlayer() && kLcsCarpet.contains(toPt(p->getPosition())) ? 1 : 0;
		}
		return n;
	}

} // namespace

// =============================================================================================
// World adapter
// =============================================================================================

void BotEngine::eventTick(int64_t nowMs) {
	if (nowMs >= s_ev.nextRefreshMs) {
		s_ev.nextRefreshMs = nowMs + 3000;
		// --- A Piece of Cake: the KV scope the Lua quest writes (CakeQuest.KV) ---
		if (nowMs >= s_ev.nextKvMs) {
			bool found = false;
			s_ev.cakeStage = static_cast<int32_t>(botcompat::kvNumber("a_piece_of_cake", "stage", 0, &found));
			s_ev.cakeKvPresent = found;
			if (found && s_ev.cakeStage > 0) {
				s_ev.cakeLayer = static_cast<int32_t>(botcompat::kvNumber("a_piece_of_cake", "currentLayer", 0));
				s_ev.cakeProgress = static_cast<int32_t>(botcompat::kvNumber("a_piece_of_cake", "layerProgress", 0));
				s_ev.cakeWindow = botcompat::kvBool("a_piece_of_cake", "eatingWindowActive", false);
				s_ev.cakeWindowStart = static_cast<int64_t>(botcompat::kvNumber("a_piece_of_cake", "eatingWindowStartedAt", 0));
				s_ev.golemsLured = static_cast<int32_t>(botcompat::kvNumber("a_piece_of_cake", "golemsLured", 0));
				s_ev.substances = static_cast<int32_t>(botcompat::kvNumber("a_piece_of_cake", "substancesDelivered", 0));
			}
			// #30 stage 3: Brutus there (the next server save after the cake fell), the end-of-event
			// cleanup (bridge gone), and the occurrence id the errands belong to. 15 s: a key a test
			// world never wrote costs a DB read per get.
			if (found && s_ev.cakeStage == 3 && nowMs >= s_ev.nextMarkKvMs) {
				s_ev.nextMarkKvMs = nowMs + 15000;
				s_ev.cakeBrutusActive = botcompat::kvBool("a_piece_of_cake", "brutusAndBonusActive", false);
				s_ev.cakeEndCleaned = botcompat::kvBool("a_piece_of_cake", "eventEndCleanedUp", false);
				s_ev.cakeRunId = std::llround(botcompat::kvNumber("a_piece_of_cake", "questStartedAt", 0));
			}
			// A key that does not exist costs KVStore a DB read per get: poll it every 10 s until
			// the quest has written it once (from then on it lives in the KV cache). 10 s: one cheap query, and
			// a stage set by `/cakequest` is seen quickly (60 s made the client check race it).
			s_ev.nextKvMs = nowMs + (found ? 3000 : 10000);
		}
		// Live raid golems per city, only while stage 1 runs (or the event is forced).
		const bool cakeForced = s_ev.forcedUntil[evIdx(EventId::CAKE)] > nowMs;
		// The whole city box (raid spots, baker and machine), so a golem being lured to the machine
		// still counts for its city.
		for (size_t i = 0; i < 5; ++i) {
			s_ev.golems[i] = 0;
			auto &cl = s_cakeLure.city[i];
			cl.golemPos.clear();
			if (s_ev.cakeStage != 1 && !cakeForced) {
				cl.prevLive = cl.spawned = cl.luredSince = 0;
				continue;
			}
			const auto b = cityBox(i);
			const Position c(static_cast<uint16_t>((b.x0 + b.x1) / 2), static_cast<uint16_t>((b.y0 + b.y1) / 2), 7);
			const int32_t rx = (b.x1 - b.x0) / 2 + 1, ry = (b.y1 - b.y0) / 2 + 1;
			for (const auto &spec : Spectators().find<Monster>(c, false, rx, rx, ry, ry)) {
				if (spec && !spec->isRemoved() && spec->getHealth() > 0 && spec->getPosition().z == 7 && lower(spec->getName()) == kGolemName
				    && b.contains(toPt(spec->getPosition()))) {
					s_ev.golems[i]++;
					s_cakeWorkSeenMs[i] = nowMs; // #31 stay-until-done grace
					cl.golemPos.push_back(spec->getPosition());
				}
			}
			// Golems the city received since it was last empty (a raid, or a second one on top):
			// the kill reserve is a share of these (botevent::cake::killAllowed).
			const int32_t live = s_ev.golems[i];
			if (live == 0) {
				cl.spawned = cl.luredSince = 0;
			} else if (live > cl.prevLive) {
				cl.spawned += live - cl.prevLive;
			}
			cl.prevLive = live;
		}
		// Lure bookkeeping: drop claims on golems that are gone, recount the city crowds, the
		// substances bots carry, and the lure share of the golem budget.
		for (auto it = s_cakeLure.claim.begin(); it != s_cakeLure.claim.end();) {
			const auto c = g_game().getCreatureByID(it->first);
			it = (!isGolem(c) || !eventRuns_.count(it->second)) ? s_cakeLure.claim.erase(it) : std::next(it);
		}
		for (auto &cl : s_cakeLure.city) {
			cl.bots = cl.lurers = cl.busy = cl.incoming = 0;
		}
		s_cakeLure.held = 0;
		for (const auto &[g, r] : eventRuns_) {
			if (r.ev != EventId::CAKE || r.stage != 1) {
				continue;
			}
			auto &cl = s_cakeLure.city[std::min<uint8_t>(r.site, 4)];
			if (r.phase == Phase::TRAVEL || r.phase == Phase::APPROACH) {
				cl.incoming++;
			}
			if (r.phase == Phase::PERFORM) {
				cl.bots++;
				const auto lit = s_cakeLure.runs.find(g);
				if (lit != s_cakeLure.runs.end() && lit->second.roleSet && lit->second.role == botevent::cake::Role::LURE) {
					cl.lurers++;
					cl.busy += lit->second.phase != CakeLurePhase::NONE ? 1 : 0;
				}
			}
			if (!r.virt) {
				const auto it = guidToIndex_.find(g);
				if (it != guidToIndex_.end()) {
					if (const auto p = bots_[it->second].getPlayer()) {
						s_cakeLure.held += static_cast<int32_t>(p->getItemTypeCount(kSubstance));
					}
				}
			}
		}
		botevent::cake::LureBudget lb;
		lb.lured = s_ev.golemsLured;
		lb.lureGoal = LURE_GOAL;
		lb.substances = s_ev.substances;
		lb.held = s_cakeLure.held;
		lb.subGoal = SUBSTANCE_GOAL;
		lb.dropPct = GOLEM_DROP_PCT;
		// Owner decision (#10): sequential phases on the core's counters, not the goals-left split.
		const auto ph = botevent::cake::stage1Phase(lb);
		if (ph != s_cakeLure.phase && (s_ev.cakeStage == 1 || cakeForced)) {
			botlog::debug("[EVENT] cake phase {} -> {} substances={} lured={} held={} afterSec={}", botevent::cake::stage1PhaseName(s_cakeLure.phase),
			                botevent::cake::stage1PhaseName(ph), lb.substances, lb.lured, lb.held,
			                s_cakeLure.phaseSinceMs ? (nowMs - s_cakeLure.phaseSinceMs) / 1000 : 0);
			s_cakeLure.phase = ph;
			s_cakeLure.phaseSinceMs = nowMs;
		}
		s_cakeLure.sharePct = botevent::cake::phaseSharePct(lb);
		// The edible ground floor of the cake tower (stage 2): one shared scan for every bot.
		if ((s_ev.cakeStage == 2 || cakeForced) && nowMs >= s_ev.nextCakeScanMs) {
			s_ev.nextCakeScanMs = nowMs + 5000;
			s_ev.cakeEdible.clear();
			for (int32_t x = kCakeTower.x0; x <= kCakeTower.x1; ++x) {
				for (int32_t y = kCakeTower.y0; y <= kCakeTower.y1; ++y) {
					const Position p(static_cast<uint16_t>(x), static_cast<uint16_t>(y), 7);
					if (tileHasEdible(g_game().map.getTile(p))) {
						s_ev.cakeEdible.push_back(p);
					}
				}
			}
		} else if (s_ev.cakeStage != 2 && !cakeForced) {
			s_ev.cakeEdible.clear();
		}
		// #30 stage 3: Brutus The Baker (spawned by the core) and the walkable cake base.
		if (s_ev.cakeStage == 3) {
			if (s_ev.brutusId != 0) {
				const auto c = g_game().getCreatureByID(s_ev.brutusId);
				if (!c || c->isRemoved()) {
					botlog::debug("[EVENT] mark brutus gone id={}", s_ev.brutusId);
					s_ev.brutusId = 0;
				} else {
					s_ev.brutusPos = c->getPosition();
				}
			}
			if (s_ev.brutusId == 0 && nowMs >= s_ev.nextBrutusScanMs) {
				s_ev.nextBrutusScanMs = nowMs + 10000;
				for (const auto &cr : Spectators().find<Npc>(kBrutusPos, false, 6, 6, 6, 6)) {
					if (cr && !cr->isRemoved() && lower(cr->getName()) == kBrutusName) {
						s_ev.brutusId = cr->getID();
						s_ev.brutusPos = cr->getPosition();
						botlog::debug("[EVENT] mark brutus seen id={} pos=({},{},{}) kvActive={}", s_ev.brutusId, s_ev.brutusPos.x, s_ev.brutusPos.y,
						                s_ev.brutusPos.z, s_ev.cakeBrutusActive ? 1 : 0);
						break;
					}
				}
			}
			if (nowMs >= s_ev.nextBaseScanMs) {
				s_ev.nextBaseScanMs = nowMs + 30000;
				const size_t before = s_ev.cakeBase.size();
				s_ev.cakeBase.clear();
				for (int32_t x = kCakeTower.x0; x <= kCakeTower.x1; ++x) {
					for (int32_t y = kCakeTower.y0; y <= kCakeTower.y1; ++y) {
						const Position p(static_cast<uint16_t>(x), static_cast<uint16_t>(y), 7);
						if (cakeBaseWalkable(p)) {
							s_ev.cakeBase.push_back(p);
						}
					}
				}
				if (s_ev.cakeBase.size() != before) {
					botlog::debug("[EVENT] mark base tiles={} (was {})", s_ev.cakeBase.size(), before);
				}
			}
		} else {
			s_ev.brutusId = 0;
			s_ev.cakeBase.clear();
		}
		// --- Halloween: The Mutated Pumpkin, a creature the Lua globalevent spawns ---
		if (s_ev.pumpkinId != 0) {
			const auto c = g_game().getCreatureByID(s_ev.pumpkinId);
			if (!c || c->isRemoved() || c->getHealth() <= 0) {
				botlog::debug("[EVENT] pumpkin gone id={} lastPos=({},{},{}) engaged={}", s_ev.pumpkinId, s_ev.pumpkinPos.x,
				                s_ev.pumpkinPos.y, s_ev.pumpkinPos.z, [this] {
									uint32_t n = 0;
									for (const auto &[g, r] : eventRuns_) {
										n += (r.ev == EventId::HALLOWEEN && r.engaged) ? 1 : 0;
									}
									return n;
								}());
				s_ev.pumpkinKills++;
				s_ev.pumpkinId = 0;
			} else {
				s_ev.pumpkinPos = c->getPosition();
				s_ev.pumpkinHpPct = c->getMaxHealth() > 0 ? static_cast<int32_t>(static_cast<int64_t>(c->getHealth()) * 100 / c->getMaxHealth()) : 0;
			}
		}
		if (s_ev.pumpkinId == 0 && nowMs >= s_ev.nextPumpkinScanMs) {
			s_ev.nextPumpkinScanMs = nowMs + 10000;
			if (const auto p = nearestMonsterNamed(toPos(kPumpkinSite.stand), kPumpkinName, 45)) {
				s_ev.pumpkinId = p->getID();
				s_ev.pumpkinPos = p->getPosition();
				botlog::debug("[EVENT] pumpkin seen id={} pos=({},{},{})", s_ev.pumpkinId, s_ev.pumpkinPos.x, s_ev.pumpkinPos.y, s_ev.pumpkinPos.z);
			}
		}
	}

	// --- Full Moon: the scheduler's "full_moon" window + werecreatures alive on Grimvale's surface, every 10 s.
	if (nowMs >= s_ev.nextMoonMs) {
		s_ev.nextMoonMs = nowMs + 10000;
		const bool wasActive = s_ev.moonKvActive;
		const auto moon = botcompat::eventView("full_moon");
		s_ev.moonKvFound = moon.found;
		s_ev.moonKvActive = moon.active;
		s_ev.moonEndTs = moon.end;
		const int32_t before = s_ev.weresLive;
		s_ev.weresLive = 0;
		const bool moonForced = s_ev.forcedUntil[evIdx(EventId::FULL_MOON)] > nowMs;
		if (s_ev.moonKvActive || moonForced) {
			const auto &r = kGrimvaleSite.region;
			const Position c(static_cast<uint16_t>((r.x0 + r.x1) / 2), static_cast<uint16_t>((r.y0 + r.y1) / 2), 7);
			const int32_t rx = (r.x1 - r.x0) / 2 + 1, ry = (r.y1 - r.y0) / 2 + 1;
			for (const auto &m : Spectators().find<Monster>(c, false, rx, rx, ry, ry)) {
				if (m && !m->isRemoved() && m->getHealth() > 0 && r.contains(toPt(m->getPosition())) && isWerecreatureName(lower(m->getName()))) {
					s_ev.weresLive++;
				}
			}
		}
		// Latched: the surface respawns (90 s at the base rate), so a moment with every werecreature
		// killed must not end every run; a full moon whose surface never had one (a live GM start:
		// the spawns change at the next boot) never opens.
		s_ev.moonWeresSeen = s_ev.moonKvActive && (s_ev.moonWeresSeen || s_ev.weresLive > 0);
		if (wasActive != s_ev.moonKvActive || (before == 0) != (s_ev.weresLive == 0)) {
			botlog::debug("[EVENT] full_moon world kv={} active={} endTs={} weresLive={} weresSeen={} forced={}", s_ev.moonKvFound ? 1 : 0, s_ev.moonKvActive ? 1 : 0,
			                s_ev.moonEndTs, s_ev.weresLive, s_ev.moonWeresSeen ? 1 : 0, moonForced ? 1 : 0);
		}
	}

	// --- Mini World Changes (Stampede, Fury Gates), every 10 s. Each is rolled by its own script at startup
	// (data-global/scripts/world_changes/): Stampede keeps the day's roll in KV `stampede` / `active`; a Fury
	// Gate is "on" when its overlay put a gate on the map.
	if (nowMs >= s_ev.nextMwcMs) {
		s_ev.nextMwcMs = nowMs + 10000;
		// Stampede: the calendar AND Terrified Elephants seen on the strip during this occurrence (latched:
		// mini_world_changes.lua tops them up every 20 min, so a cleared strip does not end every run).
		const bool stampWas = s_ev.stampKvActive;
		s_ev.stampKvFound = g_kv().scoped("stampede")->get("active").has_value();
		s_ev.stampKvActive = botcompat::kvBool("stampede", "active", false);
		s_ev.stampEndTs = 0;
		const int32_t elBefore = s_ev.elephantsLive;
		s_ev.elephantsLive = 0;
		const bool stampForced = s_ev.forcedUntil[evIdx(EventId::STAMPEDE)] > nowMs;
		if (s_ev.stampKvActive || stampForced) {
			const auto &r = kStampedeSite.region;
			const Position c(static_cast<uint16_t>((r.x0 + r.x1) / 2), static_cast<uint16_t>((r.y0 + r.y1) / 2), 7);
			const int32_t rx = (r.x1 - r.x0) / 2 + 1, ry = (r.y1 - r.y0) / 2 + 1;
			for (const auto &m : Spectators().find<Monster>(c, false, rx, rx, ry, ry)) {
				if (m && !m->isRemoved() && m->getHealth() > 0 && r.contains(toPt(m->getPosition())) && lower(m->getName()) == kElephantName) {
					s_ev.elephantsLive++;
				}
			}
		}
		s_ev.stampSeen = s_ev.stampKvActive && (s_ev.stampSeen || s_ev.elephantsLive > 0);
		if (stampWas != s_ev.stampKvActive || (elBefore == 0) != (s_ev.elephantsLive == 0)) {
			botlog::debug("[EVENT] stampede world kv={} active={} endTs={} elephantsLive={} seen={} forced={}", s_ev.stampKvFound ? 1 : 0,
			                s_ev.stampKvActive ? 1 : 0, s_ev.stampEndTs, s_ev.elephantsLive, s_ev.stampSeen ? 1 : 0, stampForced ? 1 : 0);
		}
		// Fury Gates: the gate on the map (fury_gates.lua loads the day's overlay at startup).
		const bool furyWas = s_ev.furyKvActive;
		const int32_t gateWas = s_ev.furyGate;
		const bool furyForced = s_ev.forcedUntil[evIdx(EventId::FURY_GATES)] > nowMs;
		s_ev.furyGate = scanFuryGate();
		s_ev.furyKvFound = true;
		s_ev.furyKvActive = s_ev.furyGate >= 0;
		s_ev.furyEndTs = 0;
		s_ev.furyLive = 0;
		if (s_ev.furyGate >= 0) {
			const Position c(static_cast<uint16_t>((kFuryDungeon.x0 + kFuryDungeon.x1) / 2), static_cast<uint16_t>((kFuryDungeon.y0 + kFuryDungeon.y1) / 2), 14);
			const int32_t rx = (kFuryDungeon.x1 - kFuryDungeon.x0) / 2 + 1, ry = (kFuryDungeon.y1 - kFuryDungeon.y0) / 2 + 1;
			for (const auto &m : Spectators().find<Monster>(c, true, rx, rx, ry, ry)) {
				s_ev.furyLive += isFuryPrey(m) ? 1 : 0;
			}
		}
		if (furyWas != s_ev.furyKvActive || gateWas != s_ev.furyGate) {
			botlog::debug("[EVENT] fury_gates world kv={} active={} endTs={} gate={} city='{}' dungeonLive={} forced={}", s_ev.furyKvFound ? 1 : 0,
			                s_ev.furyKvActive ? 1 : 0, s_ev.furyEndTs, s_ev.furyGate, s_ev.furyGate >= 0 ? kFury[s_ev.furyGate].city : "-", s_ev.furyLive,
			                furyForced ? 1 : 0);
			// crystal #88: the live gate is a tile bot pathfinding routes around (Tile::setBotAvoidStepTiles); Kazordoon's
			// exit is next to it and bots put out there routed / chased straight back in (furyStray=1312 in one arm).
			// The event's own STEP onto it moves with FLAG_NOLIMIT, which the avoid test does not see.
			std::vector<Position> avoid;
			if (s_ev.furyGate >= 0 && s_ev.furyGate < 10) {
				avoid.push_back(toPos(kFury[s_ev.furyGate].site.gate));
			}
			botlog::debug("[EVENT] fury gate avoid tiles={}{}", avoid.size(),
			                avoid.empty() ? std::string() : fmt::format(" at=({},{},{})", avoid[0].x, avoid[0].y, avoid[0].z));
			s_furyAvoid = std::move(avoid); // #85: one list with the Orcsoberfest teleports (applyBotAvoidTiles)
			applyBotAvoidTiles();
		}
	}

	// --- Orcsoberfest / Rise of Devovorga: the scheduler's windows, the tent, the cauldron, the core's world state.
	eventOdWorldTick(nowMs);
	// --- Last Creep Standing: the schedule (events.xml), the core's round schedule, Casper, the stage map.
	eventLcsWorldTick(nowMs);
	// --- the calendar events: the six windows, the events' world KV, nests / piñatas / cauldron / vat / NPCs.
	eventCalWorldTick(nowMs);

	// --- Winterlight Solstice: the schedule (events.xml) + both boats + the island census, every 10 s.
	if (nowMs >= s_ev.nextWlMs) {
		s_ev.nextWlMs = nowMs + 10000;
		const bool wasActive = s_ev.wlKvActive, boatWas = s_ev.wlBoat, backWas = s_ev.wlBoatBack;
		const auto wl = botcompat::eventView("winterlight");
		s_ev.wlKvFound = wl.found;
		s_ev.wlKvActive = wl.active;
		s_ev.wlEndTs = wl.end;
		const bool wlForced = s_ev.forcedUntil[evIdx(EventId::WINTERLIGHT)] > nowMs;
		// A force skips the calendar, never the boat: with the Svargrond boat inert there is no way over.
		s_ev.wlBoat = (s_ev.wlKvActive || wlForced) && wlBoatPointsAt(kWlBoatOut, kWlIslandLanding);
		s_ev.wlBoatBack = wlBoatPointsAt(kWlBoatBack, kWlSvargrondLanding);
		const int32_t liveBefore = s_ev.wlLive;
		s_ev.wlLive = 0;
		if (s_ev.wlBoat || s_ev.wlBoatBack) {
			const auto &r = kPerchtSite.region;
			const Position c(static_cast<uint16_t>((r.x0 + r.x1) / 2), static_cast<uint16_t>((r.y0 + r.y1) / 2), 7);
			const int32_t rx = (r.x1 - r.x0) / 2 + 1, ry = (r.y1 - r.y0) / 2 + 1;
			for (const auto &m : Spectators().find<Monster>(c, true, rx, rx, ry, ry)) {
				s_ev.wlLive += isPerchtPrey(m) ? 1 : 0;
			}
		}
		if (wasActive != s_ev.wlKvActive || boatWas != s_ev.wlBoat || backWas != s_ev.wlBoatBack || (liveBefore == 0) != (s_ev.wlLive == 0)) {
			botlog::debug("[EVENT] winterlight world kv={} active={} endTs={} boat={} boatBack={} islandLive={} forced={}", s_ev.wlKvFound ? 1 : 0,
			                s_ev.wlKvActive ? 1 : 0, s_ev.wlEndTs, s_ev.wlBoat ? 1 : 0, s_ev.wlBoatBack ? 1 : 0, s_ev.wlLive, wlForced ? 1 : 0);
		}
	}

	// --- The Lightbearer: the schedule (events.xml) + the core's world state, every 10 s. The world
	// key is written at boot (lightbearer.lua), so it is in the KV cache (no DB read per get).
	if (nowMs >= s_ev.nextLbMs) {
		s_ev.nextLbMs = nowMs + 10000;
		const bool wasActive = s_ev.lbKvActive;
		const int32_t wasResult = s_ev.lbResult;
		const auto lb = botcompat::eventView("lightbearer");
		s_ev.lbKvFound = lb.found;
		s_ev.lbKvActive = lb.active;
		s_ev.lbOcc = lb.start;
		s_ev.lbWorldFound = false;
		s_ev.lbWorldOcc = 0;
		s_ev.lbResult = -1;
		s_ev.lbLitTs = {};
		s_ev.lbLightings = {};
		const auto w = g_kv().scoped("lightbearer")->get("world");
		if (w && std::holds_alternative<MapType>(w->getVariant())) {
			const auto &m = std::get<MapType>(w->getVariant());
			const auto num = [&m](const std::string &k) -> int64_t {
				const auto it = m.find(k);
				return it != m.end() && it->second ? std::llround(it->second->getNumber()) : 0;
			};
			s_ev.lbWorldFound = true;
			s_ev.lbWorldOcc = num("occ");
			if (s_ev.lbWorldOcc != 0 && s_ev.lbWorldOcc == s_ev.lbOcc) {
				s_ev.lbResult = static_cast<int32_t>(num("result"));
				for (int32_t i = 0; i < LB_BASINS; ++i) {
					s_ev.lbLitTs[static_cast<size_t>(i)] = num(fmt::format("l{}", i + 1));
					s_ev.lbLightings[static_cast<size_t>(i)] = static_cast<int32_t>(num(fmt::format("n{}", i + 1)));
				}
			}
		}
		if (wasActive != s_ev.lbKvActive || wasResult != s_ev.lbResult) {
			botlog::debug("[EVENT] lightbearer world {}", lbWorldStr(static_cast<int64_t>(std::time(nullptr))));
		}
	}

	// --- Christmas: the scheduler's "christmas" window every 10 s (occ = the window's start); the
	// raid cities' goblins every 3 s while it is on (10 s while no city is raided); the Santas every 30 s.
	if (nowMs >= s_xmas.nextKvMs) {
		s_xmas.nextKvMs = nowMs + 10000;
		const bool was = s_xmas.kvActive;
		const auto ev = botcompat::eventView("christmas");
		s_xmas.kvFound = ev.found;
		s_xmas.kvActive = ev.active;
		s_xmas.occ = ev.active ? ev.start : 0;
		if (was != s_xmas.kvActive) {
			botlog::debug("[EVENT] christmas world kv={} active={} occ={} santas={}", s_xmas.kvFound ? 1 : 0, s_xmas.kvActive ? 1 : 0, s_xmas.occ, s_xmas.santas);
			s_xmas.nextSantaMs = 0;
		}
	}
	const bool gyForced = s_ev.forcedUntil[evIdx(EventId::GRYNCH)] > nowMs;
	if ((s_xmas.kvActive || gyForced) && nowMs >= s_xmas.nextScanMs) {
		bool anyRaided = false;
		for (size_t i = 0; i < static_cast<size_t>(GY_CITIES); ++i) {
			auto &c = s_xmas.city[i];
			const auto &b = kGrynch[i].box;
			c.ids.clear();
			c.pos.clear();
			std::unordered_set<uint32_t> strandedNow;
			const int32_t rx = (b.x1 - b.x0) / 2 + 1 + GY_SCAN_MARGIN, ry = (b.y1 - b.y0) / 2 + 1 + GY_SCAN_MARGIN;
			for (int32_t z = b.z0; z <= b.z1; ++z) {
				const Position ctr(static_cast<uint16_t>((b.x0 + b.x1) / 2), static_cast<uint16_t>((b.y0 + b.y1) / 2), static_cast<uint8_t>(z));
				for (const auto &m : Spectators().find<Monster>(ctr, false, rx, rx, ry, ry, false)) {
					if (isGoblin(m) && m->getPosition().z == z) {
						if (c.stranded.contains(m->getID())) {
							strandedNow.insert(m->getID());
							continue;
						}
						c.ids.push_back(m->getID());
						c.pos.push_back(m->getPosition());
					}
				}
			}
			c.stranded.swap(strandedNow);
			c.live = static_cast<int32_t>(c.ids.size());
			// A raid episode: the first goblins after a quiet city open it, later waves (+5 or more at once) are
			// counted, and it closes when cityRaided says the last wave is over.
			if (c.live > 0 && c.episodeMs == 0) {
				c.episodeMs = nowMs;
				c.spawnedEp = c.live;
				c.peak = c.live;
				c.botKillsEp = 0;
				c.raids++;
				s_xmas.raids++;
				botlog::debug("[EVENT] grynch raid start city='{}' live={} forced={}", kGrynch[i].name, c.live, gyForced ? 1 : 0);
			} else if (c.episodeMs != 0 && c.live >= c.prevLive + 5) {
				c.spawnedEp += c.live - c.prevLive;
				c.waves++;
				s_xmas.waves++;
				botlog::debug("[EVENT] grynch wave city='{}' live={} (+{}) sec={}", kGrynch[i].name, c.live, c.live - c.prevLive, (nowMs - c.episodeMs) / 1000);
			}
			if (c.live > 0) {
				c.lastLiveMs = nowMs;
			}
			c.peak = std::max(c.peak, c.live);
			if (c.episodeMs != 0 && !gyCityRaided(i, nowMs)) {
				c.over++;
				s_xmas.over++;
				botlog::debug("[EVENT] grynch raid over city='{}' sec={} spawned~{} peak={} botKills={} stranded={} bots={} incoming={}", kGrynch[i].name,
				                (nowMs - c.episodeMs) / 1000, c.spawnedEp, c.peak, c.botKillsEp, c.stranded.size(), c.bots, c.incoming);
				c.episodeMs = 0;
			}
			c.prevLive = c.live;
			anyRaided = anyRaided || c.episodeMs != 0;
		}
		for (auto &c : s_xmas.city) {
			c.bots = c.incoming = 0;
		}
		for (const auto &[g, r] : eventRuns_) {
			if (r.ev == EventId::GRYNCH) {
				auto &c = s_xmas.city[std::min<size_t>(r.site, GY_CITIES - 1)];
				(r.phase == Phase::PERFORM ? c.bots : c.incoming) += (r.phase == Phase::LEAVE) ? 0 : 1;
			}
		}
		s_xmas.nextScanMs = nowMs + (anyRaided || gyForced ? 3000 : 10000);
	} else if (!s_xmas.kvActive && !gyForced) {
		for (auto &c : s_xmas.city) {
			c.live = c.prevLive = 0;
			c.episodeMs = 0;
			c.ids.clear();
			c.pos.clear();
		}
	}
	if (nowMs >= s_xmas.nextSantaMs) {
		s_xmas.nextSantaMs = nowMs + 30000;
		const int32_t before = s_xmas.santas;
		s_xmas.santas = 0;
		for (size_t i = 0; i < static_cast<size_t>(SANTA_N); ++i) {
			uint32_t id = 0;
			if (s_xmas.kvActive || s_ev.forcedUntil[evIdx(EventId::SANTA)] > nowMs) {
				for (const auto &n : Spectators().find<Npc>(kSantaCity[i].pos, false, 4, 4, 4, 4)) {
					if (n && !n->isRemoved() && n->getPosition().z == kSantaCity[i].pos.z && lower(n->getName()) == kSantaName) {
						id = n->getID();
						s_xmas.santaPos[i] = n->getPosition();
						break;
					}
				}
			}
			s_xmas.santaId[i] = id;
			s_xmas.santas += id != 0 ? 1 : 0;
		}
		if (before != s_xmas.santas) {
			botlog::debug("[EVENT] christmas santas={}/{} (was {}) kvActive={} occ={}", s_xmas.santas, SANTA_N, before, s_xmas.kvActive ? 1 : 0, s_xmas.occ);
		}
	}

	// --- 60 s summary while anything is going on ---
	if (nowMs >= s_ev.nextSummaryMs) {
		s_ev.nextSummaryMs = nowMs + 60000;
		bool anyShown = false;
		for (const auto &spec : botevent::eventTable()) {
			int32_t stage = 0;
			const bool active = eventActive(spec.id, &stage);
			std::array<uint32_t, 4> ph {};
			uint32_t virt = 0, total = 0;
			for (const auto &[g, r] : eventRuns_) {
				if (r.ev != spec.id) {
					continue;
				}
				total++;
				ph[static_cast<size_t>(r.phase)]++;
				virt += r.virt ? 1 : 0;
			}
			if (!active && total == 0) {
				continue;
			}
			anyShown = true;
			const size_t i = evIdx(spec.id);
			const auto &v = s_ev.verdicts[i];
			std::string world;
			if (spec.id == EventId::CAKE) {
				world = fmt::format("stage={} layer={} progress={} window={} golemsLured={} substances={} golemsLive={},{},{},{},{} edible={}",
				                    s_ev.cakeStage, s_ev.cakeLayer, s_ev.cakeProgress, s_ev.cakeWindow ? 1 : 0, s_ev.golemsLured, s_ev.substances,
				                    s_ev.golems[0], s_ev.golems[1], s_ev.golems[2], s_ev.golems[3], s_ev.golems[4], s_ev.cakeEdible.size());
			} else if (spec.id == EventId::FULL_MOON) {
				world = fmt::format("seasonalKv={} calendarActive={} endTs={} weresLive={} weresSeen={} wereKills={}", s_ev.moonKvFound ? 1 : 0, s_ev.moonKvActive ? 1 : 0,
				                    s_ev.moonEndTs, s_ev.weresLive, s_ev.moonWeresSeen ? 1 : 0, s_ev.wereKills);
			} else if (spec.id == EventId::STAMPEDE) {
				world = fmt::format("seasonalKv={} calendarActive={} endTs={} elephantsLive={} seen={} elephantKills={}", s_ev.stampKvFound ? 1 : 0,
				                    s_ev.stampKvActive ? 1 : 0, s_ev.stampEndTs, s_ev.elephantsLive, s_ev.stampSeen ? 1 : 0, s_ev.elephantKills);
			} else if (spec.id == EventId::FURY_GATES) {
				world = fmt::format("seasonalKv={} calendarActive={} endTs={} gate={} city='{}' dungeonLive={} furyKills={} gateSteps={} gateBounces={} exitSteps={}",
				                    s_ev.furyKvFound ? 1 : 0, s_ev.furyKvActive ? 1 : 0, s_ev.furyEndTs, s_ev.furyGate,
				                    s_ev.furyGate >= 0 ? kFury[s_ev.furyGate].city : "-", s_ev.furyLive, s_ev.furyKills, s_ev.gateSteps, s_ev.gateBounces, s_ev.exitSteps);
			} else if (spec.id == EventId::LIGHTBEARER) {
				world = lbWorldStr(static_cast<int64_t>(std::time(nullptr)));
			} else if (spec.id == EventId::GRYNCH) {
				world = gyWorldStr(nowMs);
			} else if (spec.id == EventId::SANTA) {
				world = fmt::format("seasonalKv={} calendarActive={} occ={} santas={}/{}", s_xmas.kvFound ? 1 : 0, s_xmas.kvActive ? 1 : 0, s_xmas.occ, s_xmas.santas, SANTA_N);
			} else if (spec.id == EventId::WINTERLIGHT) {
				world = fmt::format("seasonalKv={} calendarActive={} endTs={} boat={} boatBack={} islandLive={}", s_ev.wlKvFound ? 1 : 0,
				                    s_ev.wlKvActive ? 1 : 0, s_ev.wlEndTs, s_ev.wlBoat ? 1 : 0, s_ev.wlBoatBack ? 1 : 0, s_ev.wlLive);
			} else if (spec.id == EventId::LCS_ROUND) {
				world = fmt::format("seasonalKv={} calendarActive={} world={} casper={} built={} roundOn={} nextIn={}s wins={}/{} result={}", s_lcs.kvFound ? 1 : 0,
				                    s_lcs.kvActive ? 1 : 0, s_lcs.world ? 1 : 0, s_lcs.casper ? 1 : 0, s_lcs.built ? 1 : 0, s_lcs.roundOn ? 1 : 0,
				                    s_lcs.nextTs ? s_lcs.nextTs - static_cast<int64_t>(std::time(nullptr)) : -1, s_lcs.wins, s_lcs.held, s_lcs.result);
			} else if (isOdEvent(spec.id)) {
				world = spec.id == EventId::DEVO_INCARNATION || spec.id == EventId::DEVO_REWARD || spec.id == EventId::DEVO_GIRL || spec.id == EventId::DEVO_LAIR
					? fmt::format("seasonalKv={} calendarActive={} occ={} stage={} rumbled={} s2done={} sub='{}' result={} portals={} reward={}", s_od.dvKvFound ? 1 : 0,
				                  s_od.dvKvActive ? 1 : 0, s_od.dvOcc, s_od.dvStage, s_od.dvRumbled ? 1 : 0, s_od.dvS2done ? 1 : 0, s_od.dvSub, s_od.dvResult,
				                  odPortalsOpen() ? 1 : 0, odRewardOpen() ? 1 : 0)
					: fmt::format("seasonalKv={} calendarActive={} tent={} cauldron='{}' islandLive={} orgersLive={}", s_od.orKvFound ? 1 : 0, s_od.orKvActive ? 1 : 0,
				                  s_od.tent ? 1 : 0, s_od.cauldron >= 0 ? kOrTowns[s_od.cauldron].name : "-", s_od.islandLive, s_od.orgersLive);
			} else if (isCalEvent(spec.id)) {
				world = eventCalWorldStr(spec.id);
			} else {
				world = fmt::format("pumpkin={} hp={}% pos=({},{},{}) pumpkinKills={}", s_ev.pumpkinId, s_ev.pumpkinHpPct, s_ev.pumpkinPos.x,
				                    s_ev.pumpkinPos.y, s_ev.pumpkinPos.z, s_ev.pumpkinKills);
			}
			botlog::debug("[EVENT] 60s ev={} active={} stage={} forced={} runs={} (travel={} approach={} perform={} leave={} virt={}) "
			                "totals join={} arrive={} leave={} abort={} bites={} biteMiss={} kills={} looted={} delivered={} "
			                "verdicts yes={} level={} premium={} voc={} cap={} roll={} full={} | {}",
			                botevent::eventName(spec.id), active ? 1 : 0, stage, s_ev.forcedUntil[i] > nowMs ? 1 : 0, total, ph[0], ph[1], ph[2], ph[3],
			                virt, s_ev.joins[i], s_ev.arrives[i], s_ev.leaves[i], s_ev.aborts[i], s_ev.bites, s_ev.biteMiss, s_ev.kills, s_ev.looted,
			                s_ev.delivered, v[0], v[3], v[4], v[5], v[6], v[7], v[8], world);
			if (spec.id == EventId::CAKE && stage == 3) {
				// #30 closed loop: steps the core counted vs failed (target stepOk >= 90 %), completions, trips.
				std::array<uint32_t, 4> mph {};
				uint32_t mruns = 0;
				for (const auto &[g, r] : eventRuns_) {
					if (r.ev == EventId::CAKE && r.stage == 3) {
						mruns++;
						mph[static_cast<size_t>(r.phase)]++;
					}
				}
				uint64_t fails = 0;
				std::string fs;
				for (const auto &[k, n] : s_ev.markFails) {
					fails += n;
					fs += fmt::format(" {}={}", k, n);
				}
				const uint64_t steps = s_ev.markIsle + s_ev.markMachine;
				auto trips = s_ev.markTripSec;
				std::sort(trips.begin(), trips.end());
				botlog::debug("[EVENT] 60s mark runs={} (travel={} approach={} perform={} leave={}) steps={} isle={} machine={} byCity={},{},{},{},{} stepOk={}% "
				                "helps={} items={} cupcakes={} done={} gos={} fails={} ({}) join done={} awaitBrutus={} asleep={} tripSec p50={} max={} "
				                "brutus={} brutusKv={} base={} reads={}",
				                mruns, mph[0], mph[1], mph[2], mph[3], steps, s_ev.markIsle, s_ev.markMachine, s_ev.markCity[0], s_ev.markCity[1], s_ev.markCity[2],
				                s_ev.markCity[3], s_ev.markCity[4], (steps + fails) ? steps * 100 / (steps + fails) : 100, s_ev.markHelps, s_ev.markItems,
				                s_ev.markCupcakes, s_ev.markDone, s_ev.markGos, fails, fs.empty() ? std::string() : fs.substr(1), s_ev.markJoinDone,
				                s_ev.markJoinBrutus, s_ev.markJoinAsleep, trips.empty() ? 0 : trips[trips.size() / 2], trips.empty() ? 0 : trips.back(),
				                s_ev.brutusId, s_ev.cakeBrutusActive ? 1 : 0, s_ev.cakeBase.size(), s_ev.markReads);
			}
			if (spec.id == EventId::WINTERLIGHT) {
				// #58 closed loop: boat steps that landed (target boatOk >= 95 %), runs that reached the island
				// (target arriveOk >= 90 %), no bot left on the island (exitStuck 0), kills by creature.
				botlog::debug("[EVENT] 60s winterlight runs={} (travel={} approach={} perform={} leave={} virt={}) {}", total, ph[0], ph[1], ph[2], ph[3], virt,
				                wlClosedLoopStr());
			}
			if (isOdEvent(spec.id)) {
				// #85 / #68 closed loop.
				botlog::debug("[EVENT] 60s {} runs={} (travel={} approach={} perform={} leave={} virt={}) {}", botevent::eventName(spec.id), total, ph[0], ph[1], ph[2],
				                ph[3], virt, odLoopStr(spec.id));
			}
			if (spec.id == EventId::LCS_ROUND) {
				// #68 closed loop.
				botlog::debug("[EVENT] 60s lcs_round runs={} (travel={} approach={} perform={} leave={} virt={}) {}", total, ph[0], ph[1], ph[2], ph[3], virt, lcsLoopStr());
			}
			if (isCalEvent(spec.id)) {
				// Closed loop.
				botlog::debug("[EVENT] 60s {} runs={} (travel={} approach={} perform={} leave={} virt={}) {}", botevent::eventName(spec.id), total, ph[0], ph[1], ph[2],
				                ph[3], virt, eventCalLoopStr(spec.id));
			}
			if (spec.id == EventId::LIGHTBEARER) {
				// #52 closed loop: lightings the core counted vs failed (target litOk >= 90 %), torches, trips.
				botlog::debug("[EVENT] 60s lightbearer runs={} (travel={} approach={} perform={} leave={}) {}", total, ph[0], ph[1], ph[2], ph[3], lbClosedLoopStr());
			}
			if (spec.id == EventId::GRYNCH) {
				// #59 closed loop: arrivals in a raided city that made a kill (target engaged >= 60 %).
				botlog::debug("[EVENT] 60s grynch runs={} (travel={} approach={} perform={} leave={} virt={}) {}", total, ph[0], ph[1], ph[2], ph[3], virt, gyLoopStr());
			}
			if (spec.id == EventId::SANTA) {
				// #59 closed loop: presents the core recorded vs failed visits (target presentOk >= 90 %).
				botlog::debug("[EVENT] 60s santa runs={} (travel={} approach={} perform={} leave={}) {}", total, ph[0], ph[1], ph[2], ph[3], santaLoopStr());
			}
			if (spec.id == EventId::CAKE && stage == 1) {
				std::string cities;
				for (size_t c = 0; c < 5; ++c) {
					const auto &cl = s_cakeLure.city[c];
					cities += fmt::format(" {}:live={},bots={},lurers={},cap={},incoming={},busy={},start={},aggro={},ok={},fail={},capMove={},capLeave={}", kRaid[c].site.name,
					                      s_ev.golems[c], cl.bots, cl.lurers, botevent::cake::lurerCap(s_ev.golems[c]), cl.incoming, cl.busy, cl.starts, cl.aggro,
					                      cl.success, cl.failed, cl.capMoves, cl.capLeaves);
				}
				botlog::debug("[EVENT] 60s lure share={}% held={} claims={} switches={} roles->lure={} ->kill={} spared={} |{}", s_cakeLure.sharePct,
				                s_cakeLure.held, s_cakeLure.claim.size(), s_cakeLure.switches, s_cakeLure.rolesToLure, s_cakeLure.rolesToKill, s_ev.spared, cities);
				// v3 (#31) closed-loop line: success rate and the v3 fix counters, all cities summed.
				uint64_t st = 0, ok = 0, lost = 0, stall = 0, pass = 0, esc = 0, boxed = 0, push = 0, narw = 0, hand = 0, yref = 0, skipC = 0, kil = 0, farX = 0;
				for (const auto &cl : s_cakeLure.city) {
					st += cl.starts;
					ok += cl.success;
					const auto la = cl.fails.find("lost_aggro");
					lost += la != cl.fails.end() ? la->second : 0;
					const auto sa = cl.fails.find("stalled");
					stall += sa != cl.fails.end() ? sa->second : 0;
					pass += cl.passes;
					esc += cl.escapes;
					boxed += cl.boxed;
					push += cl.pushes;
					narw += cl.narrow;
					hand += cl.handoffs;
					yref += cl.yieldRefused;
					skipC += cl.pickSkipCloser;
					kil += cl.killed;
					farX += cl.extractedFar;
				}
				botlog::debug("[EVENT] 60s lure-v3 starts={} success={} rate={}% rateExHandoff={}% lost_aggro={} stalled={} pass={} escape={} boxed={} push={} narrow={} handoff={} yieldRefused={} pickSkipCloser={} killed={} extractedFar={}",
				                st, ok, st ? ok * 100 / st : 0, (st > hand) ? ok * 100 / (st - hand) : 0, lost, stall, pass, esc, boxed, push, narw, hand, yref, skipC, kil, farX);
				// v4 (#31) closed-loop line: golem_lost by cause (target <= 17 per stage-1 run), fix counters.
				std::map<std::string, uint64_t> why;
				uint64_t gl = 0, cuts = 0, leash = 0, href = 0;
				for (const auto &cl : s_cakeLure.city) {
					for (const auto &[k, v] : cl.lostWhy) {
						why[k] += v;
						gl += v;
					}
					cuts += cl.legCuts;
					leash += cl.leashStops;
					href += cl.handoffRefused;
				}
				std::string whyS;
				for (const auto &[k, v] : why) {
					whyS += fmt::format(" {}={}", k, v);
				}
				botlog::debug("[EVENT] 60s lure-v4 golem_lost={} legCuts={} leashStops={} handoffRefused={} lostWhy=({})", gl, cuts, leash, href,
				                whyS.empty() ? std::string() : whyS.substr(1));
			}
		}
		if (anyShown) {
			// crystal #73 / #75 / #88 closed loop (totals since load; thresholds at s_guards).
			size_t bansLive = 0;
			for (const auto &[g, v] : s_guards.bans) {
				for (const auto &b : v) {
					bansLive += b.untilMs > nowMs ? 1 : 0;
				}
			}
			botlog::debug("[EVENT] 60s guards defendResume={} stuckBans={} bansLive={} stuckSkip={} nomoveCuts={} houseEscapes={} houseEscapeFails={} "
			                "furyFc=down:{},up:{},fail:{} furyStrandHome={} furyStray={} furyStrayRepeat={} pzWaits={} pzWaitExpired={} crowdRetargets={} crowdWaits={} "
			                "pzWaitDone={} pzRefuge=stay:{},home:{},local:{},none:{} pzRuneSkips={} walkFastFails={} viaWalks={} viaRoutes={} viaOk={} nearSteps={}",
			                s_guards.defendResume, s_guards.stuckBans, bansLive, s_guards.stuckSkip, s_guards.nomoveCuts, s_guards.houseEscapes,
			                s_guards.houseEscapeFails, s_guards.furyFcDown, s_guards.furyFcUp, s_guards.furyFcFails, s_guards.furyStrandHome,
			                s_guards.furyStray, s_guards.furyStrayRepeat, s_guards.pzWaits, s_guards.pzWaitExpired, s_guards.crowdRetargets, s_guards.crowdWaits,
			                s_guards.pzWaitDone, s_guards.pzRefugeStay, s_guards.pzRefugeHome, s_guards.pzRefugeLocal, s_guards.pzRefugeNone, s_guards.pzRuneSkips,
			                s_guards.walkFastFails, s_guards.viaWalks, s_guards.viaRoutes, s_guards.viaOk, s_guards.nearSteps);
		}
	}
}

bool BotEngine::eventHoldsPzRune(const BotState &bot, uint16_t runeId) {
	if (bot.hibernated || eventRuns_.count(bot.guid) == 0) {
		return false;
	}
	s_guards.pzRuneSkips++;
	if (s_guards.pzRuneSkips <= 20 || s_guards.pzRuneSkips % 500 == 0) {
		botlog::debug("[EVENT] pz-rune skip bot='{}' guid={} rune={} at=({},{},{}) total={}", bot.name, bot.guid, runeId, bot.currentPos.x, bot.currentPos.y,
		                bot.currentPos.z, s_guards.pzRuneSkips);
	}
	return true;
}

void botSetRaidAvoidTiles(std::vector<Position> tiles) {
	s_raidAvoid = std::move(tiles);
	applyBotAvoidTiles();
}

void BotEngine::noteEventDefendResume(BotState &bot) {
	const auto it = eventRuns_.find(bot.guid);
	if (it == eventRuns_.end()) {
		return;
	}
	auto &run = it->second;
	s_guards.defendResume++;
	// #52 round 3: a fight during a TOWN leg's PZ wait renews the lock (official: every hit keeps the in-fight
	// condition), so the hold counts from the fight's end, bounded by PZ_WAIT_MAX_MS from the wait's start
	// (round 3 arm 3: the walk from the basin to Lucius' road fought Necromancers and Plaguesmiths for 170 s
	// and reached the quiet spot 1 s before the 180 s hold ran out, 9 of 10 waits).
	if (run.pzWaitMs > 0 && OTSYS_TIME() - run.pzWaitFirstMs < PZ_WAIT_MAX_MS) {
		run.pzWaitMs = OTSYS_TIME();
	}
	botlog::debug("[EVENT] defend-resume bot='{}' guid={} ev={} phase={} leg={} at=({},{},{}) total={}", bot.name, bot.guid, botevent::eventName(run.ev),
	                botevent::phaseName(run.phase), botevent::legName(run.leg), bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, s_guards.defendResume);
	castLog(bot, fmt::format("EVENT: attacker dead, back to the {} run", botevent::eventName(run.ev)));
}

// Is this event (stage) running in the world? Read from the adapter cache, never from a date.
bool BotEngine::eventActive(EventId ev, int32_t* stage) const {
	const int64_t now = OTSYS_TIME();
	const bool forced = s_ev.forcedUntil[evIdx(ev)] > now;
	if (ev == EventId::CAKE) {
		int32_t st = s_ev.cakeStage;
		bool golems = false;
		for (const int32_t g : s_ev.golems) {
			golems = golems || g > 0;
		}
		// Stage 3 (#30): Brutus' mark errand, until the end-of-event cleanup takes the bridge away.
		bool on = st == 2 || (st == 1 && golems) || (st == 3 && !s_ev.cakeEndCleaned);
		if (forced && !on) {
			st = st == 1 ? 1 : 2; // a forced test with no quest running goes to the isle
			on = true;
		}
		if (stage) {
			*stage = st;
		}
		return on;
	}
	if (ev == EventId::HALLOWEEN) {
		if (stage) {
			*stage = 1;
		}
		return s_ev.pumpkinId != 0 || forced;
	}
	if (ev == EventId::FULL_MOON) {
		if (stage) {
			*stage = 1;
		}
		// The calendar says full moon AND the core put werecreatures on the surface (a live GM start
		// changes the surface spawns only at the next boot, see events/full_moon.lua).
		return (s_ev.moonKvActive && s_ev.moonWeresSeen) || forced;
	}
	if (ev == EventId::STAMPEDE) {
		if (stage) {
			*stage = 1;
		}
		return (s_ev.stampKvActive && s_ev.stampSeen) || forced;
	}
	if (ev == EventId::FURY_GATES) {
		if (stage) {
			*stage = 1;
		}
		// A force skips the calendar, never the gate: with no gate on the map there is no way in.
		return s_ev.furyGate >= 0 && (s_ev.furyKvActive || forced);
	}
	if (ev == EventId::LIGHTBEARER) {
		if (stage) {
			*stage = 1;
		}
		// #52: the calendar says so AND the core's world state for this occurrence is still running
		// (result 0): a failed or won Lightbearer has nothing left to light.
		return (s_ev.lbKvActive && s_ev.lbResult == 0) || forced;
	}
	if (ev == EventId::GRYNCH) {
		if (stage) {
			*stage = 1;
		}
		// #59: the calendar's christmas window AND a city with a raid on (goblins alive, or a wave still due).
		bool raided = false;
		for (size_t i = 0; i < static_cast<size_t>(GY_CITIES) && !raided; ++i) {
			raided = s_xmas.city[i].live > 0;
		}
		return (s_xmas.kvActive && raided) || forced;
	}
	if (ev == EventId::SANTA) {
		if (stage) {
			*stage = 1;
		}
		// #59: the calendar's christmas window AND Santa Claus on the map (christmas.lua places him at boot only).
		return (s_xmas.kvActive && s_xmas.santas > 0) || forced;
	}
	if (ev == EventId::WINTERLIGHT) {
		if (stage) {
			*stage = 1;
		}
		// #58: the calendar (or a force) AND the Svargrond boat pointed at the island (s_ev.wlBoat has both):
		// the island is a boot-time overlay, so a live GM start has no island until the next boot.
		return s_ev.wlBoat;
	}
	if (ev == EventId::LCS_ROUND) {
		if (stage) {
			*stage = 1;
		}
		// #68: the calendar (or a force), Casper and the stage map on the map, and a round announced or running. A
		// force skips the calendar and the round's window, never Casper or the stage.
		return (s_lcs.kvActive || forced) && s_lcs.casper && s_lcs.built && (lcsWindowOpen() || forced);
	}
	if (isOdEvent(ev)) {
		if (stage) {
			*stage = 1;
		}
		// #85: the calendar (or a force) AND the tent teleport on the map (the island is a boot-time overlay;
		// the tent is placed only with it loaded). The Schnitzel hunt also needs the cauldron on the map.
		const bool orOpen = s_od.tent && (s_od.orKvActive || forced);
		if (ev == EventId::ORCS_ISLAND || ev == EventId::ORCS_FEEDING || ev == EventId::ORCS_GAMES || ev == EventId::ORCS_FEAST) {
			return orOpen;
		}
		// #68 stage 1: the girl waits while the world is on stage 1 (devovorga.lua: her greetings wake Devovorga);
		// stage 3: the chamber's fight phases (blooms, spawns, the cocoon, Devovorga), devo::lairOpen.
		if (ev == EventId::DEVO_GIRL) {
			return (s_od.dvKvActive || forced) && s_od.dvWorld && botevent::devo::girlAwake(s_od.dvStage, s_od.dvResult);
		}
		if (ev == EventId::DEVO_LAIR) {
			return (s_od.dvKvActive || forced) && botevent::devo::lairOpen(s_od.dvStage, s_od.dvSub, s_od.dvResult);
		}
		if (ev == EventId::ORCS_SCHNITZEL) {
			return orOpen && s_od.cauldron >= 0;
		}
		// #68: the incarnation portals lead somewhere (stage 2 after the rumble, stage 3's incarnation phase);
		// the reward room while the world reward runs. A force skips the calendar, never the core's state.
		if (ev == EventId::DEVO_INCARNATION) {
			return (s_od.dvKvActive || forced) && botevent::devo::portalsOpen(s_od.dvStage, s_od.dvRumbled, s_od.dvS2done, s_od.dvSub, s_od.dvResult);
		}
		return odRewardOpen();
	}
	if (isCalEvent(ev)) {
		if (stage) {
			*stage = 1;
		}
		// The scheduler's window (or a force) AND the event's world state (nests on the map, party time, the
		// cauldron's phase, the vat, the Demon Mother): eventCalActive.
		return eventCalActive(ev);
	}
	return false;
}

// The run's own event is still on: for the Grynch raid, its city (a raid elsewhere does not keep it going).
bool BotEngine::eventRunActive(const EventRun &run) const {
	if (run.ev == EventId::GRYNCH) {
		// The city's raid with its wave grace (a cleared first wave keeps the crowd for the second).
		const int64_t now = OTSYS_TIME();
		return s_ev.forcedUntil[evIdx(EventId::GRYNCH)] > now || (s_xmas.kvActive && gyCityRaided(std::min<size_t>(run.site, GY_CITIES - 1), now));
	}
	int32_t stNow = 0;
	if (!eventActive(run.ev, &stNow)) {
		return false;
	}
	if (run.ev == EventId::ORCS_SCHNITZEL) {
		return s_od.cauldron == static_cast<int32_t>(run.site); // #85: the cauldron moved on (the round's end)
	}
	return run.ev != EventId::CAKE || stNow == run.stage;
}

// #31 stay-until-done (strategy flag Multipliers::stayUntilDone): a bot already PERFORMING holds on when the
// event reads as over while its work is still there. Cake stage 1: golems alive in the run's raid city, or
// the quest still on stage 1 with golems seen in that city less than STAY_GRACE_MS ago (between two raid
// waves every city reads 0 for a moment, and eventActive turns false: 12:47 Sesebi left 2497 s early, the
// next raid landed ~25 s later). The run still leaves on its own time, low hp and every safety exit.
bool BotEngine::eventStayUntilDone(const BotState &bot, EventRun &run) {
	const int64_t now = OTSYS_TIME();
	if (run.phase != Phase::PERFORM || now >= run.performUntilMs || !botevent::strategyFor(run.ev, run.stage).mult.stayUntilDone) {
		run.stayHoldMs = 0;
		return false;
	}
	const char* why = nullptr;
	int32_t left = 0;
	std::string where = "-";
	if (run.ev == EventId::CAKE && run.stage == 1) {
		const size_t ci = std::min<size_t>(run.site, 4);
		where = kRaid[ci].site.name;
		left = s_ev.golems[ci];
		if (left > 0) {
			why = "work";
		} else if (s_ev.cakeStage == 1 && s_cakeWorkSeenMs[ci] > 0 && now - s_cakeWorkSeenMs[ci] < STAY_GRACE_MS) {
			why = "grace";
		}
	}
	if (!why) {
		if (run.stayHoldMs != 0) {
			botlog::debug("[EVENT] stay-until-done bot='{}' guid={} event={} city='{}' left=0 result=gone held={}s", bot.name, bot.guid, botevent::eventName(run.ev),
			                where, (now - run.stayHoldMs) / 1000);
			run.stayHoldMs = 0;
		}
		return false;
	}
	if (run.stayHoldMs == 0) {
		run.stayHoldMs = now;
		s_stayHolds++;
		botlog::debug("[EVENT] stay-until-done bot='{}' guid={} event={} city='{}' left={} why={} runLeft={}s", bot.name, bot.guid, botevent::eventName(run.ev), where,
		                left, why, (run.performUntilMs - now) / 1000);
	}
	return true;
}

// The run's event for a performing bot: on, or held on by stay-until-done (logs the hold's end on resume).
bool BotEngine::eventPerformActive(const BotState &bot, EventRun &run) {
	if (eventRunActive(run)) {
		if (run.stayHoldMs != 0) {
			botlog::debug("[EVENT] stay-until-done bot='{}' guid={} event={} result=resumed held={}s", bot.name, bot.guid, botevent::eventName(run.ev),
			                (OTSYS_TIME() - run.stayHoldMs) / 1000);
			run.stayHoldMs = 0;
		}
		return true;
	}
	return eventStayUntilDone(bot, run);
}

// #59: the raided city to go to, cake stage 1's rule (botevent::cake::pickCity): live goblins against the trip
// (~0.4 s per tile, plus a boat/carpet ride from another town) and the event bots already headed there.
int32_t BotEngine::eventPickGrynchCity(const BotState &bot) const {
	botevent::cake::CityIn in[GY_CITIES];
	for (size_t i = 0; i < static_cast<size_t>(GY_CITIES); ++i) {
		in[i].live = s_xmas.city[i].live;
		const auto &site = kGrynch[i].site;
		const int32_t tiles = evCheb(bot.currentPos, toPos(site.stand));
		const bool here = site.region.contains(toPt(bot.currentPos)) || bot.townId == site.townId;
		in[i].etaSec = static_cast<int32_t>(botevent::virtualEtaMs(here ? tiles : std::min(tiles, 300), here ? 0 : 1) / 1000);
	}
	for (const auto &[g, r] : eventRuns_) {
		if (g != bot.guid && r.ev == EventId::GRYNCH) {
			in[std::min<size_t>(r.site, GY_CITIES - 1)].crowd++;
		}
	}
	return botevent::cake::pickCity(in, GY_CITIES, -1, static_cast<uint64_t>(uniform_random(0, INT32_MAX - 1)));
}

const botevent::Site* BotEngine::eventSite(const EventRun &run) const {
	if (run.ev == EventId::GRYNCH) {
		return &kGrynch[std::min<size_t>(run.site, GY_CITIES - 1)].site;
	}
	if (run.ev == EventId::SANTA) {
		return &kSantaSite[std::min<size_t>(run.site, SANTA_N - 1)];
	}
	if (run.ev == EventId::WINTERLIGHT) {
		return &kPerchtSite;
	}
	if (run.ev == EventId::ORCS_ISLAND) {
		return &kOrIslandSite;
	}
	if (run.ev == EventId::ORCS_FEEDING) {
		return &kOrFeedSite;
	}
	if (run.ev == EventId::ORCS_SCHNITZEL) {
		return &s_orSchnSite[std::min<size_t>(run.site, OR_TOWNS - 1)];
	}
	if (run.ev == EventId::DEVO_INCARNATION) {
		return &kDevoInc[std::min<size_t>(run.site, 4)].site;
	}
	if (run.ev == EventId::LCS_ROUND) {
		return &kLcsSite;
	}
	if (run.ev == EventId::DEVO_REWARD) {
		return &kDevoRewardSite[std::min<size_t>(run.site, 2)];
	}
	if (run.ev == EventId::ORCS_GAMES) {
		return &kOrGamesSite;
	}
	if (run.ev == EventId::ORCS_FEAST) {
		return &kOrFeastSite;
	}
	if (run.ev == EventId::DEVO_GIRL || run.ev == EventId::DEVO_LAIR) {
		return &kDevoLairSite;
	}
	if (run.ev == EventId::LIGHTBEARER) {
		return &kLbSite[std::min<uint8_t>(run.site, LB_SITES - 1)].site;
	}
	if (isCalEvent(run.ev)) {
		return eventCalSite(run);
	}
	if (run.ev == EventId::HALLOWEEN) {
		return &kPumpkinSite;
	}
	if (run.ev == EventId::FULL_MOON) {
		return &kGrimvaleSite;
	}
	if (run.ev == EventId::STAMPEDE) {
		return &kStampedeSite;
	}
	if (run.ev == EventId::FURY_GATES) {
		return &kFury[std::min<uint8_t>(run.site, 9)].site;
	}
	if (run.ev == EventId::CAKE) {
		if (run.stage == 3) {
			return run.site >= MARK_SITE_ISLE ? &kCakeIsle : &kMarkSite[run.site];
		}
		return run.stage == 1 ? &kRaid[std::min<uint8_t>(run.site, 4)].site : &kCakeIsle;
	}
	return nullptr;
}

bool BotEngine::isEventPerforming(uint32_t guid) const {
	const auto it = eventRuns_.find(guid);
	return it != eventRuns_.end() && it->second.phase == Phase::PERFORM && !it->second.virt;
}

// #10 golem supply: during stage 1 a bot that is not performing a cake run does not fight a Cake
// Golem that attacks it (tickIdleDefense walks it off instead). In scale2 those fights (304) and the
// killers emptied a 100-golem raid in ~3 min. Golems walk at speed 95, so any bot outwalks them.
bool BotEngine::eventSparesMonster(const BotState &bot, const std::shared_ptr<Creature> &monster) const {
	// #68: Last Creep Standing's slime puddles are the stage's traps (nothing can be hurt there): never fought.
	if (monster && kLcsStage.contains(toPt(monster->getPosition())) && lower(monster->getName()) == "slime puddle") {
		s_lcs.puddlesSpared++;
		return true;
	}
	if (!isGolem(monster)) {
		return false;
	}
	const bool forced = s_ev.forcedUntil[evIdx(EventId::CAKE)] > OTSYS_TIME();
	if (s_ev.cakeStage != 1 && !forced) {
		return false;
	}
	if (isEventPerforming(bot.guid)) {
		return false; // the cake strategy picks its own targets
	}
	s_ev.spared++;
	return true;
}

// =============================================================================================
// Join
// =============================================================================================

bool BotEngine::tryJoinEvent(BotState &bot, int32_t forceRoll) {
	const bool enabled = s_ev.enabledOverride >= 0 ? s_ev.enabledOverride == 1 : g_configManager().getBoolean(BOT_EVENT_ENABLE);
	if (!enabled || isEventRunning(bot.guid) || bot.isQuestBot) {
		return false;
	}
	// Active events, weighted by their table weight.
	std::vector<const botevent::EventSpec*> act;
	std::vector<int32_t> w;
	for (const auto &spec : botevent::eventTable()) {
		if (eventActive(spec.id)) {
			act.push_back(&spec);
			w.push_back(std::max(1, spec.weight));
		}
	}
	if (act.empty()) {
		return false;
	}
	const auto* spec = act[act.size() == 1 ? 0 : weightedPick(w)];
	const auto player = bot.getPlayer();
	int32_t running = 0;
	for (const auto &[g, r] : eventRuns_) {
		running += r.ev == spec->id ? 1 : 0;
	}
	botevent::JoinIn in;
	in.enabled = true;
	in.active = true;
	in.level = player ? static_cast<int32_t>(player->getLevel()) : static_cast<int32_t>(bot.cachedLevel);
	in.premium = player ? player->isPremium() : true; // the bot account is premium; a hibernated bot has no Player to ask
	in.vocBit = static_cast<uint8_t>(huntVocBit(getBaseVocation(bot.vocationId)));
	in.maxHp = player ? static_cast<int32_t>(player->getMaxHealth()) : botevent::estimatedMaxHp(in.vocBit, in.level);
	in.running = running;
	in.cap = std::max(0, std::min(spec->cap, static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_MAX_BOTS))));
	in.chancePct = static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_JOIN_CHANCE_PCT));
	in.roll = forceRoll > 0 ? std::clamp(forceRoll, 1, 100) : uniform_random(1, 100);
	int32_t stage = 0;
	eventActive(spec->id, &stage);
	botevent::cake::Hunger hunger = botevent::cake::Hunger::HUNGRY;
	botevent::cake::BiteState bites;
	if (spec->id == EventId::CAKE && stage == 2) {
		// #3: a bot that ate its 12 bites this window does not roll the cake again until the next
		// window opens; nor inside the 90 s bite cooldown (Crystal's own limits, the player's storages).
		bites = cakeBiteRead(bot.guid, player);
		hunger = botevent::cake::hunger(bites, s_ev.cakeWindow, s_ev.cakeWindowStart, static_cast<int64_t>(std::time(nullptr)), MAX_BITES, BITE_COOLDOWN_S);
		in.limitReached = hunger != botevent::cake::Hunger::HUNGRY;
	} else if (spec->id == EventId::CAKE && stage == 1 && s_cakeLure.sharePct >= 100) {
		// #10: substances done, so every stage-1 bot is a lurer: no more of them than the cities' lurer slots.
		int32_t slots = 0;
		for (size_t i = 0; i < 5; ++i) {
			slots += botevent::cake::lurerCap(s_ev.golems[i]);
		}
		in.cap = std::min(in.cap, slots);
	} else if (spec->id == EventId::CAKE && stage == 3) {
		// #30: the errand is the player's own (KV): a hibernated bot does not walk it.
		if (bot.hibernated || !player) {
			s_ev.markJoinAsleep++;
			return false;
		}
		// Nothing left to do: all five machines fed and the rewards taken, or Brutus not there yet.
		// Read only when the roll lets the bot go (a missing errand key costs a DB read).
		if (in.roll <= in.chancePct) {
			const auto e = errandRead(bot.guid, player, 60000);
			const auto g = botevent::cake::markNext(e, s_ev.cakeBrutusActive && s_ev.brutusId != 0, nullptr).goal;
			if (g == botevent::MarkGoal::DONE || g == botevent::MarkGoal::WAIT_BRUTUS) {
				in.limitReached = true;
				(g == botevent::MarkGoal::DONE ? s_ev.markJoinDone : s_ev.markJoinBrutus)++;
			}
		}
	}
	// Fury Gates: the gate refuses an unpromoted character (fury_gates.lua). Promoted: 5-8, exalted monk 10.
	in.promoted = player ? player->isPromoted() : ((bot.vocationId >= 5 && bot.vocationId <= 8) || bot.vocationId == 10);
	if (spec->id == EventId::LIGHTBEARER) {
		// #52: the torch and the lit basins are the player's own (KV, the core's torch Action): a
		// hibernated bot does not walk the basins. Nothing left to do = every basin it goes to is lit,
		// or it has no torch and Lucius already gave this character its one.
		if (bot.hibernated || !player) {
			s_ev.lbJoinAsleep++;
			return false;
		}
		if (in.roll <= in.chancePct) {
			const auto &lp = lbPlayerRead(bot.guid, player, 60000);
			if (lbNext(lp.s, bot.currentPos, bot.townId, in.level, 0).goal == botevent::LbGoal::DONE) {
				in.limitReached = true;
				s_ev.lbJoinDone++;
			}
		}
	}
	if (spec->id == EventId::SANTA) {
		// #59: the present is the player's own (Santa's dialog, the core's claim in the player KV): a hibernated
		// bot has no Player to talk with, so it does not go. Already given this occurrence = FULL. The KV is
		// read only when the roll lets the bot go (a missing key costs a DB read).
		if (bot.hibernated || !player) {
			s_xmas.joinAsleep++;
			return false;
		}
		if (in.roll <= in.chancePct && santaClaimRead(bot.guid, player, 60000)) {
			in.limitReached = true;
			s_xmas.joinClaimed++;
		}
	}
	if (isOdEvent(spec->id) && !eventOdJoinGate(bot, spec->id, player, in, forceRoll)) {
		return false; // #85 / #68: asleep for an awake-only errand, or the cauldron's place not known yet
	}
	if (spec->id == EventId::LCS_ROUND && !eventLcsJoinGate(bot, player, in, forceRoll)) {
		return false; // #68: asleep, or too late for the next round
	}
	if (isCalEvent(spec->id) && !eventCalJoinGate(bot, spec->id, player, in, forceRoll)) {
		return false; // asleep (every calendar errand is the player's own)
	}
	const auto verdict = botevent::decideJoin(spec->elig, in);
	s_ev.verdicts[evIdx(spec->id)][static_cast<size_t>(verdict)]++;
	if (verdict == botevent::Join::FULL && spec->id == EventId::SANTA) {
		botlog::debug("[EVENT] full bot='{}' guid={} ev=santa claimed=1 occ={} forced={}", bot.name, bot.guid, s_xmas.occ, forceRoll > 0 ? 1 : 0);
	} else if (verdict == botevent::Join::FULL && spec->id == EventId::LIGHTBEARER) {
		const auto &lp = lbPlayerRead(bot.guid, player, 60000);
		botlog::debug("[EVENT] full bot='{}' guid={} ev=lightbearer torch={} given={} lit={} reach={} lvl={} forced={}", bot.name, bot.guid,
		                lp.s.hasTorch ? 1 : 0, lp.s.torchGiven ? 1 : 0, lbMaskStr(lp.s.litMask), lbMaskStr(lbReach(in.level, 0)), in.level, forceRoll > 0 ? 1 : 0);
	} else if (verdict == botevent::Join::FULL && stage == 3) {
		botlog::debug("[EVENT] full bot='{}' guid={} ev=cake stage=3 errand={} forced={}", bot.name, bot.guid,
		                botevent::markGoalName(botevent::cake::markNext(errandRead(bot.guid, player, 60000), s_ev.cakeBrutusActive && s_ev.brutusId != 0, nullptr).goal),
		                forceRoll > 0 ? 1 : 0);
	} else if (verdict == botevent::Join::FULL && isCalEvent(spec->id)) {
		botlog::debug("[EVENT] full bot='{}' guid={} ev={} lvl={} {} forced={}", bot.name, bot.guid, botevent::eventName(spec->id), in.level,
		                eventCalWorldStr(spec->id), forceRoll > 0 ? 1 : 0);
	} else if (verdict == botevent::Join::FULL) {
		(hunger == botevent::cake::Hunger::FULL ? s_ev.fullFull : s_ev.fullCooldown)++;
		botlog::debug("[EVENT] full bot='{}' guid={} ev=cake hunger={} bites={}/{} botWindow={} window={} open={} sinceBite={}s hib={} forced={}", bot.name,
		                bot.guid, botevent::cake::hungerName(hunger), bites.bites, MAX_BITES, bites.winStart, s_ev.cakeWindowStart, s_ev.cakeWindow ? 1 : 0,
		                bites.lastBite > 0 ? static_cast<int64_t>(std::time(nullptr)) - bites.lastBite : -1, bot.hibernated ? 1 : 0, forceRoll > 0 ? 1 : 0);
	}
	if (verdict != botevent::Join::YES) {
		if (forceRoll > 0) {
			botlog::debug("[EVENT] tryjoin bot='{}' guid={} ev={} verdict={}", bot.name, bot.guid, botevent::eventName(spec->id), botevent::joinName(verdict));
		}
		return false;
	}
	return startEventRun(bot, spec->id, forceRoll > 0 ? "tryjoin" : "roll", false);
}

bool BotEngine::startEventRun(BotState &bot, EventId ev, const char* why, bool force) {
	if (isEventRunning(bot.guid)) {
		return false;
	}
	int32_t stage = 0;
	if (!eventActive(ev, &stage) && !force) {
		return false;
	}
	if (stage == 0) {
		stage = ev == EventId::CAKE ? 2 : 1;
	}
	const int64_t now = OTSYS_TIME();
	EventRun run;
	run.ev = ev;
	run.stage = stage;
	run.joinedMs = now;
	if (ev == EventId::CAKE && stage == 1) {
		// A city with live golems, weighted by how many against the trip and the crowd already
		// there (botevent::cake::pickCity). A city the raid left empty is never picked (live run: Edron got
		// no golem, and every Edron bot still went home to patrol empty streets).
		int32_t best = eventPickCakeCity(bot, -1);
		if (best < 0 && force) {
			for (size_t i = 0; i < 5; ++i) {
				if (kRaid[i].site.townId == bot.townId) {
					best = static_cast<int32_t>(i);
				}
			}
		}
		run.site = static_cast<uint8_t>(best < 0 ? 1 : best); // forced with no raid: own city, else Thais
	}
	if (ev == EventId::CAKE && stage == 3) {
		// #30: the first site is where the errand stands (a bot that already carries the mark goes to a
		// machine). The run's time is the whole errand's budget, checked only between trips.
		const auto player = bot.getPlayer();
		bool found = false;
		const auto e = errandRead(bot.guid, player, 0, &found);
		int32_t eta[5];
		markEtas(bot.currentPos, bot.townId, eta);
		const auto mn = botevent::cake::markNext(e, s_ev.cakeBrutusActive && s_ev.brutusId != 0, eta);
		run.site = mn.goal == botevent::MarkGoal::MACHINE ? static_cast<uint8_t>(mn.city) : MARK_SITE_ISLE;
		run.markKnown = player != nullptr;
		run.markArmedPrev = e.armed;
		run.markVisitedPrev = e.visited;
		run.markLegMs = now;
		const int32_t lo = std::max(30, static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_PERFORM_MIN_SEC)));
		const int32_t hi = std::max(lo, static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_PERFORM_MAX_SEC)));
		run.performUntilMs = now + uniform_random(lo, hi) * 1000LL;
		botlog::debug("[EVENT] mark start bot='{}' guid={} found={} visited={}({}) armed={} started={} item={} cupcake={} goal={} site='{}' budget={}s brutus={} runId={}",
		                bot.name, bot.guid, found ? 1 : 0, botevent::cake::markVisitedCount(e.visited), markVisitedStr(e.visited), e.armed ? 1 : 0,
		                e.started ? 1 : 0, e.item ? 1 : 0, e.cupcake ? 1 : 0, botevent::markGoalName(mn.goal), markSiteName(run.site),
		                (run.performUntilMs - now) / 1000, s_ev.brutusId, s_ev.cakeRunId);
	}
	if (ev == EventId::FURY_GATES) {
		// The day's gate (one city per day); a forced join with no gate on the map: the bot's own city's
		// gate tile, else Thais (the step then fails and the run ends `stuck`: there is no way in).
		int32_t g = s_ev.furyGate;
		for (int32_t i = 0; g < 0 && i < 10; ++i) {
			if (kFury[i].site.townId == bot.townId) {
				g = i;
			}
		}
		run.site = static_cast<uint8_t>(g < 0 ? 8 : g);
	}
	if (ev == EventId::LIGHTBEARER) {
		// #52: the first site is the errand's next goal (Lucius without a torch). The run's time is the
		// whole errand's budget, checked only between trips (cake stage 3's rule).
		const auto player = bot.getPlayer();
		const auto &lp = lbPlayerRead(bot.guid, player, 0);
		const int32_t level = player ? static_cast<int32_t>(player->getLevel()) : static_cast<int32_t>(bot.cachedLevel);
		const auto n = lbNext(lp.s, bot.currentPos, bot.townId, level, 0);
		run.site = lbSiteFor(n);
		run.lbKnown = player != nullptr;
		run.lbMaskPrev = lp.s.litMask;
		run.lbTorchPrev = lp.s.hasTorch;
		run.lbLegMs = now;
		const int32_t lo = std::max(30, static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_PERFORM_MIN_SEC)));
		const int32_t hi = std::max(lo, static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_PERFORM_MAX_SEC)));
		run.performUntilMs = now + uniform_random(lo, hi) * 1000LL;
		botlog::debug("[EVENT] lb start bot='{}' guid={} lvl={} torch={} given={} lit={} reach={} goal={} basin={} site='{}' budget={}s result={} occ={}", bot.name,
		                bot.guid, level, lp.s.hasTorch ? 1 : 0, lp.s.torchGiven ? 1 : 0, lbMaskStr(lp.s.litMask), lbMaskStr(lbReach(level, 0)),
		                botevent::lbGoalName(n.goal), n.basin + 1, kLbSite[run.site].site.name, (run.performUntilMs - now) / 1000, s_ev.lbResult, s_ev.lbOcc);
	}
	if (ev == EventId::GRYNCH) {
		// #59: a raided city by live goblins, trip and crowd; forced with no raid anywhere: the bot's own raid
		// city, else Thais.
		int32_t c = eventPickGrynchCity(bot);
		for (int32_t i = 0; c < 0 && i < GY_CITIES; ++i) {
			if (kGrynch[i].site.townId == bot.townId) {
				c = i;
			}
		}
		run.site = static_cast<uint8_t>(c < 0 ? 0 : c);
	}
	if (ev == EventId::SANTA) {
		// #59: the own town's Santa, else the shortest trip; forced with no Santa on the map: the own town's
		// Santa tile, else Thais (the visit then ends `npc_absent`). The run's time covers the whole visit
		// (set here, as the Lightbearer's), so a long trip does not get a fresh budget on arrival.
		int32_t s = santaPick(bot.currentPos, bot.townId);
		for (int32_t i = 0; s < 0 && i < SANTA_N; ++i) {
			if (kSantaCity[i].townId == bot.townId) {
				s = i;
			}
		}
		run.site = static_cast<uint8_t>(s < 0 ? 12 : s);
		const auto player = bot.getPlayer();
		run.santaKnown = player != nullptr;
		run.santaPrev = santaClaimRead(bot.guid, player, 0);
		run.santaLegMs = now;
		const int32_t lo = std::max(30, static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_PERFORM_MIN_SEC)));
		const int32_t hi = std::max(lo, static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_PERFORM_MAX_SEC)));
		run.performUntilMs = now + uniform_random(lo, hi) * 1000LL;
		botlog::debug("[EVENT] santa start bot='{}' guid={} town={} santa='{}' present={} claimed={} budget={}s occ={}", bot.name, bot.guid, bot.townId,
		                kSantaCity[run.site].city, s_xmas.santaId[run.site] != 0 ? 1 : 0, run.santaPrev ? 1 : 0, (run.performUntilMs - now) / 1000, s_xmas.occ);
	}
	if (isOdEvent(ev) && !eventOdStart(bot, run, force)) {
		return false; // #85 / #68: no site for this bot (no cauldron, no portal for its level)
	}
	if (ev == EventId::LCS_ROUND) {
		run.lcsRoundTs = s_lcs.nextTs;
		const auto player = bot.getPlayer();
		botlog::debug("[EVENT] lcs start bot='{}' guid={} town={} wand={} startsIn={}s roundOn={} realOnCarpet={} wins={}/{}", bot.name, bot.guid, bot.townId,
		                player && g_game().findItemOfType(player, kLcsWand, true, -1) ? 1 : 0, s_lcs.nextTs ? s_lcs.nextTs - static_cast<int64_t>(std::time(nullptr)) : -1,
		                s_lcs.roundOn ? 1 : 0, lcsRealOnCarpet(), s_lcs.wins, s_lcs.held);
	}
	if (isCalEvent(ev) && !eventCalStart(bot, run, force)) {
		return false; // nothing for this bot (no nest of its town left)
	}
	// crystal #75: a site this bot gave up `stuck` is not picked again for STUCK_SITE_COOLDOWN_MS (the scale wave
	// re-joined a Port Hope Santa three times, 16 min each). A forced join (GM / test hook) is not held back.
	if (!force) {
		if (auto bit = s_guards.bans.find(bot.guid); bit != s_guards.bans.end()) {
			std::erase_if(bit->second, [now](const EventGuards::Ban &b) { return b.untilMs <= now; });
			for (const auto &b : bit->second) {
				if (b.ev == ev && b.site == run.site) {
					s_guards.stuckSkip++;
					const auto* bs = eventSite(run);
					botlog::debug("[EVENT] skip bot='{}' guid={} ev={} site='{}' why=stuck_cooldown left={}s from=({},{},{}) total={}", bot.name, bot.guid,
					                botevent::eventName(ev), bs ? bs->name : "?", (b.untilMs - now) / 1000, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
					                s_guards.stuckSkip);
					return false;
				}
			}
			if (bit->second.empty()) {
				s_guards.bans.erase(bit);
			}
		}
	}
	auto &r = eventRuns_[bot.guid] = run;
	const auto* site = eventSite(r);
	s_ev.joins[evIdx(ev)]++;
	int32_t running = 0;
	for (const auto &[g, x] : eventRuns_) {
		running += x.ev == ev ? 1 : 0;
	}
	// The bot leaves whatever idle state it had; the run drives it from the next tick on.
	bot.dwellUntil = 0;
	bot.currentPOI = nullptr;
	bot.nextRerollTime = now + 3600000;
	r.virt = bot.hibernated;
	if (bot.state == BotAIState::DWELLING) {
		bot.state = BotAIState::IDLE;
	}
	botlog::debug("[EVENT] join bot='{}' guid={} ev={} stage={} site='{}' from=({},{},{}) town={} lvl={} hib={} why={} running={}",
	                bot.name, bot.guid, botevent::eventName(ev), stage, site ? site->name : "?", bot.currentPos.x, bot.currentPos.y,
	                bot.currentPos.z, bot.townId, bot.cachedLevel, bot.hibernated ? 1 : 0, why, running);
	castLog(bot, fmt::format("EVENT: joining {} (stage {}) at {}", botevent::eventName(ev), stage, site ? site->name : "?"));
	return true;
}

// =============================================================================================
// Legs
// =============================================================================================

void BotEngine::eventWalkTo(BotState &bot, EventRun &run, const Position &goal) {
	bot.walkTarget = goal;
	bot.hasWalkTarget = true;
	bot.currentPOI = nullptr;
	bot.pendingNavDest.clear();
	bot.followingCityRoute = false;
	bot.pathFailCount = 0;
	bot.state = BotAIState::IDLE;
	s_plannerWalk[bot.guid] = goal;
	s_walkTargetTimer.erase(bot.guid);
	run.walkGoal = goal;
	run.leg = Leg::WALK;
	run.legStartMs = OTSYS_TIME();
	run.moveCheckMs = 0; // crystal #75: a fresh no-progress watch per leg
	run.walkFromPos = bot.currentPos;
}

bool BotEngine::eventStartLeg(BotState &bot, EventRun &run, Leg leg, const botevent::Site &site, bool leaving) {
	auto &tries = leaving ? run.leaveTries : run.tries;
	const int64_t now = OTSYS_TIME();
	if (leg == Leg::TOWN) {
		// Lightbearer re-run: a bot that just fought is PZ-locked, and doTravel drops a pz-locked journey on its
		// first tick ("pz_abort"), so both town tries went in a second (MQ basin -> Drefia, 8 aborts). Wait the
		// lock out without spending a try (first cut: wait in place). Standing still did not do it (fix re-run 2: 9 of 10 waits expired at
		// 90 s, the basin's monsters kept the lock fresh), so the bot walks off towards its town's temple, out of
		// the spawn, as a player would, until the lock is gone (bounded: 2 x PZ_LOCKED + 60 s).
		if (const auto p = bot.hibernated ? nullptr : bot.getPlayer(); p && p->isPzLocked() && run.pzWaitMs >= 0) {
			const int64_t holdMs = g_configManager().getNumber(PZ_LOCKED) * 2 + 60000;
			if (run.pzWaitMs == 0) {
				run.pzWaitMs = now;
				run.pzRefugePicks = 0;
				run.pzRefuge = Position();
				run.pzWaitFirstMs = now;
				s_guards.pzWaits++;
				botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=town-pzwait to={} at=({},{},{}) maxSec={} fightLeftSec={} skull={} total={}", bot.name, bot.guid,
				                botevent::eventName(run.ev), site.townId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, holdMs / 1000,
				                inFightLeftMs(p) / 1000, static_cast<int>(p->getSkull()), s_guards.pzWaits);
			}
			// The hold (2 x PZ_LOCKED + 60 s, restarted by every fight) or, for a longer lock (a white skull's), the
			// in-fight condition's own time left, both within PZ_WAIT_MAX_MS of the wait's start.
			const int64_t fightLeft = inFightLeftMs(p);
			const bool holdOn = (now - run.pzWaitMs < holdMs || (fightLeft > 0 && now + fightLeft + 5000 - run.pzWaitFirstMs < PZ_WAIT_MAX_MS))
			    && now - run.pzWaitFirstMs < PZ_WAIT_MAX_MS;
			if (holdOn) {
				// Round 3 (fix re-run 2026-12-15: 13 of 14 waits expired): the walk-off went to the bot's home
				// temple, a PZ a locked bot cannot enter (or a temple on another continent the planner has no
				// way to), so the bot wedged among the Magician Quarter basin's spawns and every hit renewed the
				// lock. Now it goes to a quiet non-PZ refuge, as a player waits a lock out: where it stands if
				// no monster is near, else the site's way out of the spawn (the Lightbearer basin's `home`,
				// Lucius' road), else the nearest reachable non-PZ tile with no monster in sight.
				if (!bot.hasWalkTarget && p->listWalkDir.empty() && run.pzRefugePicks < PZ_REFUGE_MAX_PICKS) {
					const Position here = bot.currentPos;
					const auto hereTile = g_game().map.getTile(here);
					const int32_t mobsHere = hostilesNear(here, PZ_REFUGE_QUIET);
					const char* kind = nullptr;
					Position goal {};
					if (mobsHere == 0 && hereTile && !hereTile->hasFlag(TILESTATE_PROTECTIONZONE)) {
						kind = "stay";
					}
					if (!kind && run.ev == EventId::LIGHTBEARER) {
						for (const auto &ls : kLbSite) {
							if (ls.site.home.x == 0 || !ls.site.region.contains(toPt(here))) {
								continue;
							}
							const Position home = toPos(ls.site.home);
							if ((home.z != here.z || evCheb(home, here) > 4) && refugeTile(home, p->getID()) && hostilesNear(home, PZ_REFUGE_QUIET) == 0) {
								kind = "home";
								goal = home;
								break;
							}
						}
					}
					if (!kind) {
						// Same floor, within PZ_REFUGE_RADIUS, every 2nd tile; quiet first, then nearest, a
						// reachable one (A*) among the 4 best.
						std::vector<Position> mobs;
						for (const auto &m : Spectators().find<Monster>(here, false, PZ_REFUGE_RADIUS + PZ_REFUGE_QUIET, PZ_REFUGE_RADIUS + PZ_REFUGE_QUIET,
						                                                PZ_REFUGE_RADIUS + PZ_REFUGE_QUIET, PZ_REFUGE_RADIUS + PZ_REFUGE_QUIET)) {
							const auto master = m ? m->getMaster() : nullptr;
							if (m && !m->isRemoved() && m->getHealth() > 0 && m->getPosition().z == here.z && !(master && master->getPlayer())) {
								mobs.push_back(m->getPosition());
							}
						}
						std::vector<std::pair<int32_t, Position>> cands;
						for (int32_t dx = -PZ_REFUGE_RADIUS; dx <= PZ_REFUGE_RADIUS; dx += 2) {
							for (int32_t dy = -PZ_REFUGE_RADIUS; dy <= PZ_REFUGE_RADIUS; dy += 2) {
								const int32_t d = std::max(std::abs(dx), std::abs(dy));
								if (d < 4) {
									continue;
								}
								const Position c(static_cast<uint16_t>(here.x + dx), static_cast<uint16_t>(here.y + dy), here.z);
								bool quiet = true;
								for (const auto &mp : mobs) {
									if (evCheb(mp, c) <= PZ_REFUGE_QUIET) {
										quiet = false;
										break;
									}
								}
								if (quiet && refugeTile(c, p->getID())) {
									cands.emplace_back(d, c);
								}
							}
						}
						std::sort(cands.begin(), cands.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
						std::vector<Direction> dirs;
						for (size_t i = 0; i < cands.size() && i < 4; ++i) {
							dirs.clear();
							if (p->getPathTo(cands[i].second, dirs, 0, 0, true, false, PZ_REFUGE_RADIUS + 6)) {
								kind = "local";
								goal = cands[i].second;
								break;
							}
						}
					}
					const bool stay = kind && kind[0] == 's';
					if (stay && run.pzRefuge == here) {
						return true; // still standing in the quiet spot already logged
					}
					if (!stay) {
						run.pzRefugePicks++; // a stay is free: re-checked every tick, it costs one spectator scan
					}
					const char* how = kind ? kind : "none";
					if (!kind) {
						s_guards.pzRefugeNone++;
					} else if (stay) {
						s_guards.pzRefugeStay++;
					} else if (kind[0] == 'h') {
						s_guards.pzRefugeHome++;
					} else {
						s_guards.pzRefugeLocal++;
					}
					run.pzRefuge = stay ? here : goal;
					if (goal.x != 0) {
						bot.walkTarget = goal;
						bot.hasWalkTarget = true;
						bot.currentPOI = nullptr;
						bot.pendingNavDest.clear();
						bot.followingCityRoute = false;
						bot.pathFailCount = 0;
						bot.state = BotAIState::IDLE;
						s_plannerWalk[bot.guid] = goal;
						s_walkTargetTimer.erase(bot.guid);
					}
					botlog::debug("[EVENT] pz-refuge bot='{}' guid={} ev={} kind={} at=({},{},{}) mobsHere={} to=({},{},{}) pick={} waitSec={}", bot.name,
					                bot.guid, botevent::eventName(run.ev), how, here.x, here.y, here.z, mobsHere, goal.x, goal.y, goal.z, run.pzRefugePicks,
					                (now - run.pzWaitMs) / 1000);
				}
				return true;
			}
			s_guards.pzWaitExpired++;
			botlog::debug("[EVENT] pz-wait expired bot='{}' guid={} ev={} sec={} fightLeftSec={} skull={} picks={} at=({},{},{}) total={}", bot.name, bot.guid,
			                botevent::eventName(run.ev), (now - run.pzWaitFirstMs) / 1000, fightLeft / 1000, static_cast<int>(p->getSkull()), run.pzRefugePicks,
			                bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, s_guards.pzWaitExpired);
			run.pzWaitMs = -1; // once per run; the tries below run as before
		} else if (run.pzWaitMs > 0) {
			s_guards.pzWaitDone++;
			botlog::debug("[EVENT] pz-wait done bot='{}' guid={} ev={} sec={} picks={} at=({},{},{}) total={}", bot.name, bot.guid, botevent::eventName(run.ev),
			                (now - run.pzWaitMs) / 1000, run.pzRefugePicks, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, s_guards.pzWaitDone);
			run.pzWaitMs = 0;
		}
		if (bot.hasWalkTarget && run.leg != Leg::WALK) {
			bot.hasWalkTarget = false; // the walk-off above, if any
			clearPlannerWalk(bot.guid);
		}
		tries.town++;
		startTravel(bot, site.townId);
		const bool ok = bot.travelDestTownId == site.townId || bot.state == BotAIState::TRAVELING;
		botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=town to={} ok={} try={} hib={}", bot.name, bot.guid,
		                botevent::eventName(run.ev), site.townId, ok ? 1 : 0, tries.town, bot.hibernated ? 1 : 0);
		if (ok) {
			run.leg = Leg::TOWN;
			run.legStartMs = now;
			run.phase = leaving ? Phase::LEAVE : Phase::TRAVEL;
		}
		return ok;
	}
	if (leg == Leg::SCRIPT) {
		const uint32_t id = leaving ? site.backScriptId : site.legScriptId;
		const HuntScript* script = nullptr;
		for (const auto &s : huntScripts_) {
			if (s.id == id) {
				script = &s;
				break;
			}
		}
		if (!script || script->travelToWaypoints.empty()) {
			tries.script++;
			botlog::warn("[EVENT] leg bot='{}' guid={} ev={} leg=script id={} -> missing", bot.name, bot.guid, botevent::eventName(run.ev), id);
			return false;
		}
		// Walk in first when no row of the leg is near: a bot landing by boat at the Edron harbour
		// (33255,31840) is in "another component" for the route oracle, which skipped every row up to
		// the NPC ride and fell back to boarding it with a teleport (runs 4 and 6). A city walk to the
		// first row is an ordinary planner walk.
		if (!leaving && tries.walk < 2) { // leaves the final walk to the stand at least 2 of its 4 tries
			int32_t nearD = INT32_MAX;
			for (const auto &w : script->travelToWaypoints) {
				if (w.pos.z == bot.currentPos.z && w.type != WaypointType::NPC_INTERACT) {
					nearD = std::min(nearD, evCheb(w.pos, bot.currentPos));
				}
			}
			if (nearD > 8) {
				tries.walk++;
				const Position first = script->travelToWaypoints.front().pos;
				eventWalkTo(bot, run, first);
				run.phase = Phase::APPROACH;
				botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-in to=({},{},{}) script={} near={} try={}", bot.name, bot.guid,
				                botevent::eventName(run.ev), first.x, first.y, first.z, id, nearD == INT32_MAX ? -1 : nearD, tries.walk);
				return true;
			}
		}
		tries.script++;
		// tryStartCityWalk's set-up, without the 1-bot-per-route reservation: a crowd shares the leg.
		bot.huntScriptId = script->id;
		bot.huntTownId = site.townId;
		bot.huntStartTime = now;
		bot.huntEndTime = now + 30 * 60 * 1000LL;
		bot.huntKillCount = 0;
		bot.huntWaypointIdx = 0;
		bot.huntPatrolCycles = 0;
		bot.huntTargetId = 0;
		bot.huntChaseFailCount = 0;
		bot.huntIgnoredMonsters.clear();
		bot.huntWaypointSkipCount = 0;
		beginHuntPhase(bot, HuntPhase::TRAVEL_TO);
		// A bot that just landed by boat at the leg's dock starts at the dock row, not back in town.
		const auto &wps = script->travelToWaypoints;
		// #85/#68: a retry resumes from the nearest row within 12 tiles (debug run: a bot dragged 7 tiles off the
		// Folda road's last row by Frost Trolls restarted at row 1 in Carlin, ROUTE_TOOFAR, abort stuck).
		size_t bestIdx = bot.huntWaypointIdx;
		int32_t bestD = tries.script > 1 ? 13 : 5;
		for (size_t i = 0; i < wps.size(); ++i) {
			if (wps[i].pos.z != bot.currentPos.z || wps[i].type == WaypointType::NPC_INTERACT) {
				continue;
			}
			const int32_t d = evCheb(wps[i].pos, bot.currentPos);
			if (d < bestD) {
				bestD = d;
				bestIdx = i;
			}
		}
		bot.huntWaypointIdx = bestIdx;
		run.leg = Leg::SCRIPT;
		run.legScript = script->id;
		run.legStartMs = now;
		if (!leaving) {
			run.phase = Phase::APPROACH;
		}
		botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=script id={} '{}' startWp={}/{} try={}", bot.name, bot.guid,
		                botevent::eventName(run.ev), script->id, script->name, bestIdx + 1, wps.size(), tries.script);
		return true;
	}
	if (leg == Leg::STEP) {
		// The walk-on gate (Site::gate; on the way out the Fury Dungeon's archway): get next to it, then
		// one step onto it, as the hunt system's teleport-tile step does ([WP_TELEPORT_STEP]). The core's
		// MoveEvent moves the bot (or bounces it back: fury_gates.lua refuses unpromoted / free / < 60).
		if (now < run.nextWalkMs) {
			return true; // a short walk to the gate or the last step is still settling
		}
		const auto player = bot.getPlayer();
		if (!player) {
			return false;
		}
		tries.step++;
		const Position gate = toPos(site.gate);
		const int32_t d = evCheb(gate, bot.currentPos);
		run.leg = Leg::STUCK;
		run.legStartMs = now;
		if (!leaving) {
			run.phase = Phase::APPROACH;
		}
		if (gate.z != bot.currentPos.z || d > 1) {
			if (player->listWalkDir.empty()) {
				goTo(bot, gate, 1);
			}
			run.nextWalkMs = now + 2000;
			botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=step-walk to=({},{},{}) dist={} try={}", bot.name, bot.guid,
			                botevent::eventName(run.ev), gate.x, gate.y, gate.z, d, tries.step);
			return true;
		}
		if (!player->listWalkDir.empty()) {
			player->listWalkDir.clear();
			player->stopEventWalk();
		}
		const Position from = bot.currentPos;
		const ReturnValue ret = d == 1 ? g_game().internalMoveCreature(player, getDirectionTo(from, gate, false), FLAG_NOLIMIT) : RETURNVALUE_NOERROR;
		const Position landed = player->getPosition();
		const bool moved = landed.z != gate.z || evCheb(landed, gate) > 1;
		if (moved) {
			// What the tick's jump detector would do for a jump it saw (the position is synced here).
			if (landed.z != from.z) {
				s_lastZChangeTime[bot.guid] = now;
			}
			if (bot.fcState != FloorChangeState::NONE) {
				resetFloorChange(bot);
			} else {
				zForgetBotPlanHistory(bot.guid, "teleport");
			}
			bot.currentPos = landed;
			bot.lastPos = landed;
			syncTownIdToPos(bot);
			if (run.ev == EventId::WINTERLIGHT) {
				(leaving ? s_ev.wlExitSteps : s_ev.wlBoatSteps)++;
			} else {
				(leaving ? s_ev.exitSteps : s_ev.gateSteps)++;
			}
		} else if (run.ev == EventId::WINTERLIGHT) {
			(leaving ? s_ev.wlExitFails : s_ev.wlBoatFails)++;
		} else if (!leaving) {
			s_ev.gateBounces++;
		}
		run.nextWalkMs = now + (moved ? 500 : uniform_random(2000, 3000));
		botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg={} gate=({},{},{}) -> {} landed=({},{},{}) from=({},{},{}) ret={} try={} lvl={} promoted={}", bot.name,
		                bot.guid, botevent::eventName(run.ev), leaving ? "exit-step" : "step", gate.x, gate.y, gate.z, moved ? "ok" : "fail", landed.x,
		                landed.y, landed.z, from.x, from.y, from.z, static_cast<int>(ret), tries.step, bot.cachedLevel, player->isPromoted() ? 1 : 0);
		return moved;
	}
	if (leg == Leg::WALK) {
		if (now < run.nextWalkMs) {
			return true; // a crowd wait (below) or a step's settle time
		}
		// The stand; for a site behind a gate with no authored leg (Percht Island), the tile in front of the
		// gate while the bot is still outside the region.
		Position goal = toPos(botevent::walkGoal(site, toPt(bot.currentPos)));
		// A run that starts inside a house (a house visit ended at the join, Yalahar house 3211): the planner walk
		// out gives up at once when the furniture boxes the bot in (4 tries in 8 s). Leave the house first (#75's
		// self-kick, once per run).
		if (!run.houseEscaped && !bot.hibernated) {
			if (const auto tile = g_game().map.getTile(bot.currentPos); tile && tile->getHouse()) {
				run.houseEscaped = true;
				(escapeHouseBySpell(bot, "event_leg") ? s_guards.houseEscapes : s_guards.houseEscapeFails)++;
			}
		}
		// Lightbearer re-run: 20+ bots at the Magician Quarter basin took every tile in its radius-2 circle, the
		// planner walk to the stand tile gave up 3 tiles short within a second, and the 4 tries went in 3 s
		// (20 stuck aborts). Close to the stand, aim at the free tile of the arrival circle nearest the bot;
		// all taken: wait for one without spending a try.
		const auto player = bot.hibernated ? nullptr : bot.getPlayer();
		// Round 3: the last walk failed at once. Close to the stand that is the crowd (checked below from 20 tiles
		// out); further off, on a Yalahar Lightbearer site, walk to a via checkpoint of the quarter crossing first.
		const bool fastFailed = run.walkFastFails > 0;
		const int32_t crowdReach = fastFailed ? 20 : EVENT_CROWD_REACH;
		if (fastFailed && player && !leaving && run.ev == EventId::LIGHTBEARER && site.townId == TOWN_YALAHAR
		    && (goal.z != bot.currentPos.z || evCheb(goal, bot.currentPos) > site.arriveRadius + crowdReach)) {
			// First the authored city route into the Magician Quarter (round 3 arm 2: the town leg left bots at the
			// Sunken Quarter's POI (32879,31200,7), behind a quarter gate the planner cannot open -- botnavsim
			// zroute NO-ROUTE from there to anywhere; the routes cross the gates by their mechanisms, #365).
			if ((run.viaMask & 0x80u) == 0 && bot.townId == TOWN_YALAHAR) {
				run.viaMask = static_cast<uint8_t>(run.viaMask | 0x80u);
				const Position here = bot.currentPos;
				clearPlannerWalk(bot.guid);
				if (startCityRoute(bot, "", "magician.quarter") && !bot.cityRouteWps.empty()) {
					const Position end = bot.cityRouteWps.back().pos;
					if (end.z != here.z || evCheb(end, here) > 5) {
						bot.walkTarget = end;
						bot.hasWalkTarget = true;
						bot.currentPOI = nullptr;
						bot.pendingNavDest.clear();
						bot.pathFailCount = 0;
						bot.state = BotAIState::IDLE;
						s_walkTargetTimer.erase(bot.guid);
						run.walkGoal = end;
						run.leg = Leg::WALK;
						run.legStartMs = now;
						run.moveCheckMs = 0;
						run.walkFromPos = here;
						run.viaIdx = 7; // 7 = the city route
						run.walkFastFails = 0;
						run.phase = Phase::APPROACH;
						s_guards.viaRoutes++;
						botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-via route='{}>magician.quarter' wps={} end=({},{},{}) at=({},{},{}) total={}", bot.name,
						                bot.guid, botevent::eventName(run.ev), s_lastRouteSource[bot.guid], bot.cityRouteWps.size(), end.x, end.y, end.z, here.x, here.y,
						                here.z, s_guards.viaRoutes);
						return true;
					}
					bot.followingCityRoute = false;
					bot.cityRouteWps.clear();
					bot.cityRouteIdx = 0;
				}
			}
			int32_t best = -1, bestD = INT32_MAX;
			for (int32_t i = 0; i < static_cast<int32_t>(std::size(kYalaharVia)); ++i) {
				if ((run.viaMask & (1u << i)) != 0) {
					continue;
				}
				const int32_t d = evCheb(kYalaharVia[i], bot.currentPos) + (kYalaharVia[i].z != bot.currentPos.z ? 40 : 0);
				if (d > 4 && d < bestD) {
					bestD = d;
					best = i;
				}
			}
			run.walkFastFails = 0;
			if (best >= 0) {
				run.viaMask = static_cast<uint8_t>(run.viaMask | (1u << best));
				const Position via = kYalaharVia[best];
				eventWalkTo(bot, run, via);
				run.viaIdx = static_cast<int8_t>(best);
				run.phase = Phase::APPROACH;
				s_guards.viaWalks++;
				botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-via to=({},{},{}) via={} stand=({},{},{}) at=({},{},{}) dist={} total={}", bot.name, bot.guid,
				                botevent::eventName(run.ev), via.x, via.y, via.z, best, goal.x, goal.y, goal.z, bot.currentPos.x, bot.currentPos.y,
				                bot.currentPos.z, evCheb(via, bot.currentPos), s_guards.viaWalks);
				return true;
			}
		}
		run.walkFastFails = 0;
		if (player && goal == toPos(site.stand) && goal.z == bot.currentPos.z
		    && evCheb(goal, bot.currentPos) <= site.arriveRadius + crowdReach && !standable(goal, player->getID())) {
			Position best {};
			int32_t bestD = INT32_MAX;
			for (int32_t dx = -site.arriveRadius; dx <= site.arriveRadius; ++dx) {
				for (int32_t dy = -site.arriveRadius; dy <= site.arriveRadius; ++dy) {
					const Position p(static_cast<uint16_t>(goal.x + dx), static_cast<uint16_t>(goal.y + dy), goal.z);
					if (!standable(p, player->getID())) {
						continue;
					}
					const int32_t dd = evCheb(p, bot.currentPos) * 4 + evCheb(p, goal);
					if (dd < bestD) {
						bestD = dd;
						best = p;
					}
				}
			}
			if (best.x != 0) {
				goal = best;
				s_guards.crowdRetargets++;
			} else if (run.crowdWaits < EVENT_CROWD_WAITS) {
				run.crowdWaits++;
				s_guards.crowdWaits++;
				run.nextWalkMs = now + 4000;
				if (run.crowdWaits == 1) {
					botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-crowdwait stand=({},{},{}) r={} at=({},{},{}) total={}", bot.name,
					                bot.guid, botevent::eventName(run.ev), goal.x, goal.y, goal.z, site.arriveRadius, bot.currentPos.x,
					                bot.currentPos.y, bot.currentPos.z, s_guards.crowdWaits);
				}
				if (!leaving) {
					run.phase = Phase::APPROACH;
				}
				return true;
			}
		}
		tries.walk++;
		// Round 3 arm 4: a bot 4 tiles from the basin with the free tile 1 away spent its tries in 3 s: the planner
		// walk counts itself arrived within 3 tiles, so it ended at once without a step. That close, step there.
		if (player && goal.z == bot.currentPos.z && evCheb(goal, bot.currentPos) <= 3 && goal != bot.currentPos) {
			run.leg = Leg::STUCK;
			run.nextWalkMs = now + 1500;
			if (player->listWalkDir.empty()) {
				goTo(bot, goal, 0);
			}
			if (!leaving) {
				run.phase = Phase::APPROACH;
			}
			s_guards.nearSteps++;
			botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-near to=({},{},{}) dist={} try={} total={}", bot.name, bot.guid, botevent::eventName(run.ev),
			                goal.x, goal.y, goal.z, evCheb(goal, bot.currentPos), tries.walk, s_guards.nearSteps);
			return true;
		}
		eventWalkTo(bot, run, goal);
		if (!leaving) {
			run.phase = Phase::APPROACH;
		}
		botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk to=({},{},{}) dist={} try={}", bot.name, bot.guid,
		                botevent::eventName(run.ev), goal.x, goal.y, goal.z, evCheb(goal, bot.currentPos), tries.walk);
		return true;
	}
	return false;
}

// True while a leg is still running under its own subsystem (travel / hunt leg / walk).
bool BotEngine::eventLegInFlight(BotState &bot, EventRun &run) {
	const int64_t now = OTSYS_TIME();
	switch (run.leg) {
		case Leg::TOWN:
			// #59 debug arm 1: a town trip that startTravel handed to a hunt's leave route (RECOVERY_PICK, the bot
			// was under the destination city) ended IDLE in that town with travelDestTownId still set, and the
			// run waited on it for ever. Arrived in the destination town and no longer travelling or hunting:
			// the leg is over, clear the stale destination.
			if (bot.travelDestTownId != 0 && bot.travelDestTownId == bot.townId
			    && (bot.state == BotAIState::IDLE || bot.state == BotAIState::DWELLING)) {
				botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=town stale_dest={} state={} -> done at=({},{},{})", bot.name, bot.guid,
				                botevent::eventName(run.ev), bot.travelDestTownId, static_cast<int>(bot.state), bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
				bot.travelDestTownId = 0;
				bot.travelPhase.clear();
				break;
			}
			if (bot.travelDestTownId != 0 || bot.state == BotAIState::TRAVELING) {
				return true;
			}
			break;
		case Leg::SCRIPT:
			if (bot.huntScriptId == run.legScript && bot.state == BotAIState::HUNTING) {
				return true;
			}
			if (bot.huntScriptId == run.legScript) {
				// The leg ended in another state (a fight interrupted it and it resumed elsewhere):
				// hand the hunt fields back; the run re-plans from where the bot stands.
				bot.huntScriptId = 0;
				s_huntTravelStart.erase(bot.guid);
			}
			break;
		case Leg::WALK:
			if (bot.hasWalkTarget && bot.walkTarget == run.walkGoal) {
				if (now - run.legStartMs < 6 * 60 * 1000) {
					// crystal #75: no progress. The scale wave's Port Hope Santa walk stood on (32640,32747,7), boxed in
					// inside house 3222 by its furniture, for the 4 min walk budget x 4 tries (968 s) per run. The
					// watch starts over after a gap (a fight owned the bot) or once the bot moved 3+ tiles.
					if (run.moveCheckMs == 0 || now - run.moveCheckMs > EVENT_WALK_GAP_MS || run.moveRefPos.z != bot.currentPos.z
					    || evCheb(run.moveRefPos, bot.currentPos) > 2) {
						run.moveRefPos = bot.currentPos;
						run.moveRefMs = now;
					}
					run.moveCheckMs = now;
					if (now - run.moveRefMs < EVENT_WALK_NOMOVE_MS) {
						return true;
					}
					const auto tile = g_game().map.getTile(bot.currentPos);
					if (tile && tile->getHouse() && !run.houseEscaped) {
						// Inside a house: leave it the way any character can (once per run), then plan the leg again.
						run.houseEscaped = true;
						const bool out = escapeHouseBySpell(bot, "event_walk");
						(out ? s_guards.houseEscapes : s_guards.houseEscapeFails)++;
						if (!out) {
							run.moveRefMs = now; // one more watch window, then the plain cut below
							return true;
						}
					} else {
						s_guards.nomoveCuts++;
						botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-nomove phase={} to=({},{},{}) at=({},{},{}) stillSec={} legSec={} house={} total={}",
						                bot.name, bot.guid, botevent::eventName(run.ev), botevent::phaseName(run.phase), run.walkGoal.x, run.walkGoal.y,
						                run.walkGoal.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, (now - run.moveRefMs) / 1000,
						                (now - run.legStartMs) / 1000, tile && tile->getHouse() ? 1 : 0, s_guards.nomoveCuts);
					}
					if (const auto p = bot.getPlayer(); p && !p->listWalkDir.empty()) {
						p->listWalkDir.clear();
						p->stopEventWalk();
					}
				}
				bot.hasWalkTarget = false;
				clearPlannerWalk(bot.guid);
			}
			eventWalkEnded(bot, run, now);
			break;
		default:
			return false;
	}
	run.leg = Leg::STUCK; // none in flight
	run.legScript = 0;
	return false;
}

void BotEngine::eventWalkEnded(BotState &bot, EventRun &run, int64_t now) {
	const bool atGoal = run.walkGoal.z == bot.currentPos.z && evCheb(run.walkGoal, bot.currentPos) <= 4;
	if (run.viaIdx >= 0) {
		if (atGoal) {
			s_guards.viaOk++;
		}
		botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-via {} via={} at=({},{},{}) sec={} total={}", bot.name, bot.guid,
		                botevent::eventName(run.ev), atGoal ? "ok" : "fail", run.viaIdx, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
		                (now - run.legStartMs) / 1000, s_guards.viaOk);
		run.viaIdx = -1;
		if (atGoal) {
			return; // the next WALK leg tries the stand from here
		}
	}
	if (atGoal || now - run.legStartMs >= EVENT_WALK_FAST_MS || run.walkFromPos.z != bot.currentPos.z || evCheb(run.walkFromPos, bot.currentPos) > 2) {
		return;
	}
	run.walkFastFails++;
	s_guards.walkFastFails++;
	const auto p = bot.getPlayer();
	const auto tile = g_game().map.getTile(bot.currentPos);
	botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-fastfail to=({},{},{}) at=({},{},{}) dist={} ms={} pz={} house={} pzTile={} pending={} total={}", bot.name,
	                bot.guid, botevent::eventName(run.ev), run.walkGoal.x, run.walkGoal.y, run.walkGoal.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
	                evCheb(run.walkGoal, bot.currentPos), now - run.legStartMs, p && p->isPzLocked() ? 1 : 0, tile && tile->getHouse() ? 1 : 0,
	                tile && tile->hasFlag(TILESTATE_PROTECTIONZONE) ? 1 : 0, run.walkFastFails, s_guards.walkFastFails);
}

void BotEngine::eventArrive(BotState &bot, EventRun &run) {
	const int64_t now = OTSYS_TIME();
	run.phase = Phase::PERFORM;
	const bool markRepeat = ((run.ev == EventId::CAKE && run.stage == 3) || run.ev == EventId::LIGHTBEARER) && run.arrivedMs != 0;
	run.arrivedMs = now;
	if (run.ev == EventId::GRYNCH && !run.virt) {
		// #59 engaged% row: a live arrival while the city still has goblins.
		const size_t ci = std::min<size_t>(run.site, GY_CITIES - 1);
		run.gyArrivedLive = s_xmas.city[ci].live > 0;
		s_xmas.arrivedLive += run.gyArrivedLive ? 1 : 0;
	}
	if (!(run.ev == EventId::CAKE && run.stage == 3) && run.ev != EventId::LIGHTBEARER && run.ev != EventId::SANTA
	    && !isCalEvent(run.ev)) { // budget set at the join
		const int32_t lo = std::max(30, static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_PERFORM_MIN_SEC)));
		const int32_t hi = std::max(lo, static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_PERFORM_MAX_SEC)));
		run.performUntilMs = now + uniform_random(lo, hi) * 1000LL;
	}
	run.searchUntilMs = now + 240000;
	run.virtArriveMs = 0;
	run.leg = Leg::STUCK;
	run.crowdWaits = 0; // a Lightbearer run walks on to its next basin: a fresh crowd budget there
	run.pzWaitMs = 0;
	if (!markRepeat) {
		s_ev.arrives[evIdx(run.ev)]++;
	}
	if (!run.virt && !markRepeat) {
		if (run.ev == EventId::ORCS_SCHNITZEL) {
			s_od.schnArrive[std::min<size_t>(run.site, OR_TOWNS - 1)]++;
		} else if (run.ev == EventId::DEVO_INCARNATION) {
			s_od.incArrive[std::min<size_t>(run.site, 4)]++;
		}
	}
	if (run.ev == EventId::WINTERLIGHT && !run.virt && s_ev.wlTripSec.size() < 4096) {
		s_ev.wlTripSec.push_back(static_cast<int32_t>((now - run.joinedMs) / 1000));
	}
	const auto* site = eventSite(run);
	botlog::debug("[EVENT] arrive bot='{}' guid={} ev={} stage={} site='{}' at=({},{},{}) tripSec={} tries=town:{},script:{},walk:{} stay={}s virtual={}",
	                bot.name, bot.guid, botevent::eventName(run.ev), run.stage, site ? site->name : "?", bot.currentPos.x, bot.currentPos.y,
	                bot.currentPos.z, (now - run.joinedMs) / 1000, run.tries.town, run.tries.script, run.tries.walk,
	                (run.performUntilMs - now) / 1000, run.virt ? 1 : 0);
	castLog(bot, fmt::format("EVENT: arrived at {}", site ? site->name : "?"));
}

// =============================================================================================
// Perform: build the strategy context from the core's state, decide, act
// =============================================================================================

void BotEngine::eventStopAttack(BotState &bot, const std::shared_ptr<Player> &player) {
	if (player) {
		player->setAttackedCreature(nullptr);
		player->setFollowCreature(nullptr);
	}
	bot.huntTargetId = 0;
}

namespace {
	std::string s_evEfficiencyText;
	std::map<std::string, int32_t> s_evEfficiency;

	const std::map<std::string, int32_t> &eventEfficiencies() {
		if (const std::string &text = g_configManager().getString(BOT_EVENT_EFFICIENCY_PCT); text != s_evEfficiencyText) {
			s_evEfficiencyText = text;
			std::vector<std::string> bad;
			s_evEfficiency = botefficiency::parse(text, bad);
			for (const auto &[name, pct] : s_evEfficiency) {
				bool known = name == "all";
				for (int i = 0; i < static_cast<int>(EventId::COUNT) && !known; ++i) {
					known = name == botevent::eventName(static_cast<EventId>(i));
				}
				if (!known) {
					bad.push_back(name);
				}
			}
			for (const auto &entry : bad) {
				botlog::warn("[EVENT] botEventEfficiencyPct: '{}' is not an event with a percentage, ignored", entry);
			}
			// An older config.lua names every event, and a named one does not follow all=
			if (const auto all = s_evEfficiency.find("all"); all != s_evEfficiency.end()) {
				std::string own;
				for (const auto &[name, pct] : s_evEfficiency) {
					own += pct != all->second ? fmt::format(" {}={}", name, pct) : "";
				}
				if (!own.empty()) {
					botlog::warn("[EVENT] botEventEfficiencyPct: all={}, but these events have a number of their own and keep it:{}", all->second, own);
				}
			}
		}
		return s_evEfficiency;
	}
	int32_t eventEfficiency(EventId ev) {
		return botefficiency::of(eventEfficiencies(), botevent::eventName(ev));
	}
}

int32_t BotEngine::eventEfficiencyOf(uint32_t guid) const {
	const auto it = eventRuns_.find(guid);
	return it == eventRuns_.end() ? 0 : eventEfficiency(it->second.ev);
}
bool BotEngine::eventBelowFull() {
	return std::ranges::any_of(eventEfficiencies(), [](const auto &e) { return e.second < botefficiency::FULL; });
}
std::string BotEngine::eventEfficiencyText() {
	const auto &list = eventEfficiencies();
	std::string out = fmt::format("all={}", botefficiency::of(list, "all"));
	for (const auto &[name, pct] : list) {
		if (name != "all" && pct != botefficiency::of(list, "all")) {
			out += fmt::format(", {}={}", name, pct);
		}
	}
	return out;
}

bool BotEngine::eventAttack(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, const std::shared_ptr<Creature> &target) {
	if (!player || !target) {
		return false;
	}
	if (run.targetId != target->getID()) {
		run.targetId = target->getID();
		run.engaged = true;
		botlog::debug("[EVENT] attack bot='{}' guid={} ev={} target='{}' id={} dist={} targetHp={}%", bot.name, bot.guid,
		                botevent::eventName(run.ev), target->getName(), run.targetId, evCheb(target->getPosition(), bot.currentPos),
		                target->getMaxHealth() > 0 ? static_cast<int64_t>(target->getHealth()) * 100 / target->getMaxHealth() : 0);
	}
	run.corpsePos = target->getPosition();
	bot.huntTargetId = run.targetId; // the "busy with a monster" contract every busy-gate reads
	if (player->getAttackedCreature() != target) {
		player->setAttackedCreature(target);
	}
	castSpell(bot, target);
	chaseTarget(bot, target);
	return true;
}

bool BotEngine::eventPerform(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player) {
	if (!player) {
		return false;
	}
	if (isCalEvent(run.ev)) {
		return eventCalPerform(bot, run, player); // (its own displaced check: the vintage run has two sites)
	}
	const int64_t now = OTSYS_TIME();
	const auto* site = eventSite(run);
	// Moved off the site by something else (a recovery teleport, a death elsewhere, a GM): the
	// strategy's walk goals are a continent away now. Scale run 1: two bots teleported to their
	// temples kept walking to a cake tile 1000 tiles off for 14 minutes (top BOTCOST, "poi").
	if (site) {
		const auto &r = site->region;
		const Position &p = bot.currentPos;
		const bool nearSite = p.x + DISPLACED_MARGIN >= r.x0 && p.x <= r.x1 + DISPLACED_MARGIN && p.y + DISPLACED_MARGIN >= r.y0
			&& p.y <= r.y1 + DISPLACED_MARGIN && p.z >= r.z0 && p.z <= r.z1;
		if (!nearSite) {
			// #85: a Schnitzel round ends (the boss died or the cauldron moved) by throwing everyone in the lair
			// out beside the cauldron: the run's own finish, not a displacement.
			if (run.ev == EventId::ORCS_SCHNITZEL && p.z == site->home.z && evCheb(p, toPos(site->home)) <= 10) {
				endEventRun(bot, "round_over", false);
				return false;
			}
			endEventRun(bot, "displaced", true);
			return false;
		}
	}
	if (run.ev == EventId::CAKE && run.stage == 3) {
		return eventMarkPerform(bot, run, player);
	}
	if (run.ev == EventId::LIGHTBEARER) {
		return eventLbPerform(bot, run, player);
	}
	if (run.ev == EventId::SANTA) {
		return eventSantaPerform(bot, run, player);
	}
	if (isOdEvent(run.ev)) {
		return eventOdPerform(bot, run, player); // #85 Orcsoberfest / #68 Rise of Devovorga
	}
	if (run.ev == EventId::LCS_ROUND) {
		return eventLcsPerform(bot, run, player); // #68 Last Creep Standing
	}

	// Attack upkeep every tick (castSpell / chaseTarget keep their own cadence).
	std::shared_ptr<Creature> target = run.targetId ? g_game().getCreatureByID(run.targetId) : nullptr;
	const bool targetAlive = target && !target->isRemoved() && target->getHealth() > 0;
	if (run.targetId != 0 && !targetAlive) {
		if (run.ev == EventId::CAKE) {
			run.kills++;
			s_ev.kills++;
			run.corpseUntilMs = now + 10000;
			botlog::debug("[EVENT] kill bot='{}' guid={} ev=cake target=golem kills={} at=({},{},{})", bot.name, bot.guid, run.kills,
			                run.corpsePos.x, run.corpsePos.y, run.corpsePos.z);
		} else if (run.targetId == s_ev.pumpkinId) {
			// The pumpkin died under this bot's attack: say so now (the world scan notices 0-3 s later,
			// and in between the strategy would read "not found" instead of "killed").
			run.kills++;
			botlog::debug("[EVENT] kill bot='{}' guid={} ev=halloween target=pumpkin id={} at=({},{},{})", bot.name, bot.guid, run.targetId,
			                s_ev.pumpkinPos.x, s_ev.pumpkinPos.y, s_ev.pumpkinPos.z);
			s_ev.pumpkinKills++;
			s_ev.pumpkinId = 0;
		} else if (run.ev == EventId::FULL_MOON) {
			run.kills++;
			s_ev.wereKills++;
			run.engaged = false; // between creatures: the event's end may send the bot home now
			botlog::debug("[EVENT] kill bot='{}' guid={} ev=full_moon target=were id={} kills={} at=({},{},{}) weresLive={}", bot.name, bot.guid,
			                run.targetId, run.kills, run.corpsePos.x, run.corpsePos.y, run.corpsePos.z, s_ev.weresLive);
		} else if (run.ev == EventId::GRYNCH) {
			// #59: the goblin this bot fought is gone (killed by it or by someone else hitting it too).
			auto &gc = s_xmas.city[std::min<size_t>(run.site, GY_CITIES - 1)];
			run.kills++;
			s_xmas.kills++;
			if (run.gyArrivedLive && run.kills == 1) {
				s_xmas.engagedRuns++; // counted at the first kill, so the 60 s line is current while runs go on
			}
			gc.botKills++;
			gc.botKillsEp++;
			run.engaged = false; // between goblins: a cleared city may send the bot home now
			botlog::debug("[EVENT] kill bot='{}' guid={} ev=grynch target=goblin id={} kills={} at=({},{},{}) city='{}' cityLive={} chaseSec={}", bot.name, bot.guid,
			                run.targetId, run.kills, run.corpsePos.x, run.corpsePos.y, run.corpsePos.z, kGrynch[std::min<size_t>(run.site, GY_CITIES - 1)].name, gc.live,
			                run.gyTargetId == run.targetId && run.gyTargetMs ? (now - run.gyTargetMs) / 1000 : -1);
			run.gyTargetId = 0;
			run.gyTargetMs = 0;
		} else if (run.ev == EventId::WINTERLIGHT) {
			run.kills++;
			const std::string &nm = s_ev.mwcTarget[bot.guid];
			const int32_t pi = botevent::winterlight::preyIndex(lower(nm));
			const bool shared = run.targetId != 0 && std::ranges::find(s_ev.wlKillIds, run.targetId) != s_ev.wlKillIds.end();
			if (shared) {
				s_ev.wlSharedKills++;
			} else {
				s_ev.wlKillIds[s_ev.wlKillPos++ % s_ev.wlKillIds.size()] = run.targetId;
				if (pi >= 0) {
					s_ev.wlKills[static_cast<size_t>(pi)]++;
				}
			}
			run.engaged = false; // between creatures: the event's end may send the bot home now
			botlog::debug("[EVENT] kill bot='{}' guid={} ev=winterlight target='{}' id={} kills={} shared={} at=({},{},{}) islandLive={}", bot.name, bot.guid, nm,
			                run.targetId, run.kills, shared ? 1 : 0, run.corpsePos.x, run.corpsePos.y, run.corpsePos.z, s_ev.wlLive);
		} else if (run.ev == EventId::STAMPEDE || run.ev == EventId::FURY_GATES) {
			run.kills++;
			(run.ev == EventId::STAMPEDE ? s_ev.elephantKills : s_ev.furyKills)++;
			run.engaged = false; // between creatures: the change's end may send the bot home now
			botlog::debug("[EVENT] kill bot='{}' guid={} ev={} target='{}' id={} kills={} at=({},{},{}) live={}", bot.name, bot.guid,
			                botevent::eventName(run.ev), s_ev.mwcTarget[bot.guid], run.targetId, run.kills, run.corpsePos.x, run.corpsePos.y, run.corpsePos.z,
			                run.ev == EventId::STAMPEDE ? s_ev.elephantsLive : s_ev.furyLive);
		}
		eventStopAttack(bot, player);
		run.targetId = 0;
		target = nullptr;
	}
	// Low health is checked every tick, not on the 500 ms decision cadence: one area hit plus the
	// global healer can cross the retreat line and back inside a single decision gap (debug arm 1).
	// Under utamo vita the damage drains mana first, so health stays full until the mana is gone:
	// the pool is health + mana then (#58 camera: a level 142 druid in a Percht pack went from 4320
	// mana to dead in 5 s at 100 % health, and the retreat never fired).
	const bool shielded = player->hasCondition(CONDITION_MANASHIELD);
	const int64_t maxHpNow = static_cast<int64_t>(player->getMaxHealth()) + (shielded ? static_cast<int64_t>(player->getMaxMana()) : 0);
	const int64_t hpNow = static_cast<int64_t>(player->getHealth()) + (shielded ? static_cast<int64_t>(player->getMana()) : 0);
	const bool lowNow = maxHpNow > 0 && hpNow * 100 < maxHpNow * g_configManager().getNumber(BOT_EVENT_RETREAT_HP_PCT);
	if (now < run.nextActMs && !lowNow) {
		if (targetAlive && run.targetId != 0) {
			eventAttack(bot, run, player, target);
		}
		return true;
	}
	run.nextActMs = now + 500;

	// --- context ---
	botevent::Ctx c;
	c.active = eventPerformActive(bot, run);
	c.stage = run.stage;
	c.hpPct = maxHpNow > 0 ? static_cast<int32_t>(hpNow * 100 / maxHpNow) : 100;
	c.retreatHpPct = static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_RETREAT_HP_PCT));
	c.performLeftMs = run.performUntilMs - now;
	c.engaged = run.engaged;
	std::shared_ptr<Creature> golem;
	if (run.ev == EventId::CAKE && run.stage == 2) {
		// The core's own per-player bite bookkeeping (actions_cake_bite.lua): count this window, cooldown.
		const auto bs = cakeBiteRead(bot.guid, player); // also keeps the #3 join cache current
		// A closed window counts 0: the next bite opens a new one and the core resets the count. (#3
		// debug arm: a bot that rejoined after the window closed left at once with bite_cap, 0 bites:
		// eatingWindowStartedAt keeps the old start until the next bite, so the old count matched.)
		c.bitesThisWindow = (s_ev.cakeWindow && bs.winStart == s_ev.cakeWindowStart && bs.bites > 0) ? bs.bites : 0;
		c.maxBites = MAX_BITES;
		const int64_t last = bs.lastBite;
		const int64_t since = static_cast<int64_t>(std::time(nullptr)) - last;
		c.biteCooldownLeftSec = (last > 0 && since < BITE_COOLDOWN_S) ? static_cast<int32_t>(BITE_COOLDOWN_S - since) : 0;
		// Nearest edible tile, spread out: skip tiles another eater has picked.
		// A tile chased for CAKE_REACH_MS without getting next to it is skipped for the rest of the run.
		if (run.cakePos.x != 0) {
			auto &ch = s_ev.cakeChase[bot.guid];
			// Only time spent walking counts: a bot waiting out the 90 s bite cooldown holds its tile
			// (scale run 2: 349 false "unreachable" verdicts two tiles from the cake).
			if (ch.first != run.cakePos || c.biteCooldownLeftSec > 0 || c.bitesThisWindow >= c.maxBites) {
				ch = { run.cakePos, now };
			} else if (now - ch.second > CAKE_REACH_MS && !(run.cakePos.z == bot.currentPos.z && evCheb(run.cakePos, bot.currentPos) <= 1)) {
				s_ev.cakeSkip[bot.guid].push_back(run.cakePos);
				s_ev.cakeUnreach++;
				botlog::debug("[EVENT] unreachable bot='{}' guid={} ev=cake tile=({},{},{}) at=({},{},{}) skipped={}", bot.name, bot.guid,
				                run.cakePos.x, run.cakePos.y, run.cakePos.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
				                s_ev.cakeSkip[bot.guid].size());
				s_ev.cakeChase.erase(bot.guid);
				run.cakePos = {};
				if (bot.hasWalkTarget && run.leg == Leg::WALK && bot.walkTarget == run.walkGoal) {
					bot.hasWalkTarget = false;
					clearPlannerWalk(bot.guid);
				}
			}
		}
		if (run.cakePos.x == 0 || !edibleItemAt(run.cakePos)) {
			run.cakePos = {};
			int32_t bestD = INT32_MAX;
			const auto skipIt = s_ev.cakeSkip.find(bot.guid);
			for (const auto &p : s_ev.cakeEdible) {
				const int32_t d = evCheb(p, bot.currentPos);
				if (d >= bestD) {
					continue;
				}
				if (skipIt != s_ev.cakeSkip.end() && std::find(skipIt->second.begin(), skipIt->second.end(), p) != skipIt->second.end()) {
					continue;
				}
				bool taken = false;
				for (const auto &[g, r] : eventRuns_) {
					if (g != bot.guid && r.cakePos == p) {
						taken = true;
						break;
					}
				}
				if (!taken) {
					bestD = d;
					run.cakePos = p;
				}
			}
		}
		c.edibleKnown = run.cakePos.x != 0;
		c.edibleInReach = c.edibleKnown && run.cakePos.z == bot.currentPos.z && evCheb(run.cakePos, bot.currentPos) <= 1;
	} else if (run.ev == EventId::CAKE) {
		c.substancesHeld = static_cast<int32_t>(player->getItemTypeCount(kSubstance));
		if (run.biteTries >= 3) {
			c.substancesHeld = 0; // the baker did not take them twice: stop trying (logged)
		}
		const size_t ci = std::min<uint8_t>(run.site, 4);
		auto &cl = s_cakeLure.city[ci];
		auto &L = s_cakeLure.runs[bot.guid];
		// Killers leave alone every golem a lurer holds or that is chasing a lurer.
		{
			std::shared_ptr<Creature> best;
			int32_t bestD = INT32_MAX;
			for (const auto &spec : Spectators().find<Monster>(bot.currentPos, false, 7, 7, 7, 7)) {
				if (!isGolem(spec) || spec->getPosition().z != bot.currentPos.z || s_cakeLure.claim.count(spec->getID())) {
					continue;
				}
				if (const auto t = spec->getAttackedCreature(); t && t->getPlayer()) {
					bool chasingLurer = false;
					for (const auto &[gid, owner] : s_cakeLure.claim) {
						(void)gid;
						const auto it = guidToIndex_.find(owner);
						if (it != guidToIndex_.end() && bots_[it->second].getPlayer() == t->getPlayer()) {
							chasingLurer = true;
							break;
						}
					}
					if (chasingLurer) {
						continue;
					}
				}
				const int32_t dd = evCheb(spec->getPosition(), bot.currentPos);
				if (dd < bestD) {
					bestD = dd;
					best = spec;
				}
			}
			golem = best;
		}
		c.golemInView = golem != nullptr;
		c.lootableCorpse = run.corpseUntilMs > now && substanceCorpse(run.corpsePos, nullptr) != nullptr;
		// Lure machine: role, reserve, candidates (botevent::cake::chooseRole / killAllowed).
		// Golems this bot could still work on: the city's live ones less those other lurers hold (debug
		// arm 2: five bots waited in Edron for the last golem, which one lurer already had on the hook).
		int32_t heldByOthers = 0;
		for (const auto &[gid, owner] : s_cakeLure.claim) {
			(void)gid;
			const auto rit = eventRuns_.find(owner);
			heldByOthers += (owner != bot.guid && rit != eventRuns_.end() && rit->second.site == run.site) ? 1 : 0;
		}
		c.cityGolems = std::max(0, s_ev.golems[ci] - heldByOthers);
		c.otherCityGolems = 0;
		for (size_t i = 0; i < 5; ++i) {
			c.otherCityGolems += i == ci ? 0 : s_ev.golems[i];
		}
		if (s_cakeLure.runs[bot.guid].cityHops >= LURE_MAX_HOPS) {
			c.otherCityGolems = 0; // hopped enough: wait here for the next raid
		}
		int32_t lurersHere = 0, botsHere = 0, lurersAhead = 0;
		for (const auto &[g, r] : eventRuns_) {
			if (r.ev != EventId::CAKE || r.stage != 1 || r.site != run.site || r.phase != Phase::PERFORM) {
				continue;
			}
			botsHere++;
			if (g != bot.guid) {
				const auto lit = s_cakeLure.runs.find(g);
				if (lit != s_cakeLure.runs.end() && lit->second.roleSet && lit->second.role == botevent::cake::Role::LURE) {
					lurersHere++;
					// Rank for the lurer cap: busy lurers first, then by guid, so every idle lurer of the
					// city agrees on which of them are the extra ones.
					lurersAhead += (lit->second.phase != CakeLurePhase::NONE || g < bot.guid) ? 1 : 0;
				}
			}
		}
		const int32_t lureCap = botevent::cake::lurerCap(s_ev.golems[ci]);
		const int32_t share = s_cakeLure.sharePct;
		auto setRole = [&](botevent::cake::Role role, const char* why) {
			if (L.roleSet && L.role == role) {
				return;
			}
			L.roleSet = true;
			L.role = role;
			L.noCandSinceMs = L.killIdleSinceMs = 0;
			(role == botevent::cake::Role::LURE ? s_cakeLure.rolesToLure : s_cakeLure.rolesToKill)++;
			botlog::debug("[EVENT] role bot='{}' guid={} city='{}' role={} why={} share={}% lurers={} bots={} live={}", bot.name, bot.guid,
			                kRaid[ci].site.name, botevent::cake::roleName(role), why, share, lurersHere, botsHere, c.cityGolems);
		};
		if (!L.roleSet) {
			setRole(botevent::cake::chooseRole(lurersHere, botsHere, share, c.cityGolems), "arrive");
		} else if (L.phase == CakeLurePhase::NONE && !L.roleForced) {
			if (share >= 100 && L.role != botevent::cake::Role::LURE) {
				setRole(botevent::cake::Role::LURE, "phase_lure");
			} else if (share <= 0 && L.role != botevent::cake::Role::KILL) {
				setRole(botevent::cake::Role::KILL, "phase_kill");
			}
		}
		c.killAllowed = botevent::cake::killAllowed(s_ev.golems[ci], cl.spawned, cl.luredSince, share, lurersHere + (L.role == botevent::cake::Role::LURE ? 1 : 0));
		c.lureRole = L.roleSet && L.role == botevent::cake::Role::LURE;
		c.lureBusy = L.phase != CakeLurePhase::NONE;
		if (c.lureRole && !c.lureBusy) {
			// Any golem of the city within reach that nobody holds and no killer is on.
			const auto &field = lureField(ci, now);
			for (const auto &spec : Spectators().find<Monster>(bot.currentPos, false, LURE_PICK_RADIUS, LURE_PICK_RADIUS, LURE_PICK_RADIUS, LURE_PICK_RADIUS)) {
				if (isGolem(spec) && spec->getPosition().z == bot.currentPos.z && !s_cakeLure.claim.count(spec->getID())
				    && std::find(L.skip.begin(), L.skip.end(), spec->getID()) == L.skip.end() && field.at(toPt(spec->getPosition())) != botevent::cake::FIELD_INF
				    && spec->getHealth() * 100 >= spec->getMaxHealth() * LURE_MIN_HP_PCT
				    && (spec->getAttackedCreature() == player || lureCloserPlayers(spec, player) == 0)) { // v3 (#31): the pick's rule
					c.lureCandidate = true;
					break;
				}
			}
			if (!c.lureCandidate && !cl.golemPos.empty()) {
				L.noCandSinceMs = L.noCandSinceMs ? L.noCandSinceMs : now; // reset when a lure starts (eventLure)
			}
			// A lurer that found nothing to lure for 30 s kills, if the reserve allows it.
			if (L.noCandSinceMs && now - L.noCandSinceMs > 30000 && share < 100 && !L.roleForced
			    && botevent::cake::killAllowed(s_ev.golems[ci], cl.spawned, cl.luredSince, share, lurersHere)) {
				int32_t nNear = 0, inf = 0, claimed = 0, skipped = 0;
				for (const auto &spec : Spectators().find<Monster>(bot.currentPos, false, LURE_PICK_RADIUS, LURE_PICK_RADIUS, LURE_PICK_RADIUS, LURE_PICK_RADIUS)) {
					if (!isGolem(spec)) {
						continue;
					}
					nNear++;
					inf += lureField(ci, now).at(toPt(spec->getPosition())) == botevent::cake::FIELD_INF ? 1 : 0;
					claimed += s_cakeLure.claim.count(spec->getID()) ? 1 : 0;
					skipped += std::find(L.skip.begin(), L.skip.end(), spec->getID()) != L.skip.end() ? 1 : 0;
				}
				botlog::debug("[EVENT] lure none bot='{}' guid={} city='{}' at=({},{},{}) botField={} golemsNear={} unreachable={} claimed={} skipped={} cityLive={}",
				                bot.name, bot.guid, kRaid[ci].site.name, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
				                lureField(ci, now).at(toPt(bot.currentPos)), nNear, inf, claimed, skipped, c.cityGolems);
				setRole(botevent::cake::Role::KILL, "no_lure_candidate");
				c.lureRole = false;
			}
		} else if (!c.lureRole) {
			// A killer that may not kill (the reserve) for 10 s turns lurer while lures are missing,
			// if the city has a lurer slot left (#10); else it is surplus (below).
			if (!c.killAllowed && c.cityGolems > 0 && share > 0) {
				L.killIdleSinceMs = L.killIdleSinceMs ? L.killIdleSinceMs : now;
				if (now - L.killIdleSinceMs > 10000 && run.targetId == 0 && lurersHere < lureCap && !L.roleForced) {
					setRole(botevent::cake::Role::LURE, "reserve_reached");
					c.lureRole = true;
				}
			} else {
				L.killIdleSinceMs = 0;
			}
		}
		// #10 lurer cap per city (cake::lurerCap, by live golems): an idle lurer past the cap kills if
		// killing is allowed, else it is surplus; so is a killer held by the reserve while the lurer
		// slots are full. Surplus bots go to a city with a free slot (hops permitting) or end the run.
		if (!c.lureBusy && share > 0 && run.targetId == 0 && !L.roleForced) {
			if (c.lureRole && lurersAhead >= lureCap) {
				if (share < 100 && botevent::cake::killAllowed(s_ev.golems[ci], cl.spawned, cl.luredSince, share, lurersHere)) {
					setRole(botevent::cake::Role::KILL, "lurer_cap");
					c.lureRole = false;
					cl.capToKill++;
				} else {
					c.lureSurplus = true;
				}
			} else if (!c.lureRole && !c.killAllowed && L.killIdleSinceMs && now - L.killIdleSinceMs > 10000 && lurersHere >= lureCap) {
				c.lureSurplus = true;
			}
		}
		if (c.lureSurplus && L.cityHops < LURE_MAX_HOPS) {
			for (size_t i = 0; i < 5; ++i) {
				if (i != ci) {
					const auto &oc = s_cakeLure.city[i];
					c.lureSlotsElsewhere += std::max(0, botevent::cake::lurerCap(s_ev.golems[i]) - oc.lurers - oc.incoming);
				}
			}
		}
	} else if (run.ev == EventId::FULL_MOON) {
		// The werecreature in view nearest to the bot, on its floor, inside the surface region. The one
		// it is already fighting keeps priority while alive (no target hopping).
		if (targetAlive && target->getPosition().z == bot.currentPos.z && evCheb(target->getPosition(), bot.currentPos) <= 7) {
			c.targetInView = true;
		} else {
			int32_t bestD = INT32_MAX;
			for (const auto &m : Spectators().find<Monster>(bot.currentPos, false, 7, 7, 5, 5)) {
				if (!m || m->isRemoved() || m->getHealth() <= 0 || m->getPosition().z != bot.currentPos.z || !isWerecreatureName(lower(m->getName()))
				    || !kGrimvaleSite.region.contains(toPt(m->getPosition()))) {
					continue;
				}
				const int32_t dd = evCheb(m->getPosition(), bot.currentPos);
				if (dd < bestD) {
					bestD = dd;
					target = m;
				}
			}
			c.targetInView = bestD != INT32_MAX;
		}
	} else if (run.ev == EventId::WINTERLIGHT) {
		// The nearest hostile island creature in view on the bot's floor (isPerchtPrey). The one being fought
		// keeps priority while alive (no target hopping).
		if (targetAlive && target->getPosition().z == bot.currentPos.z && evCheb(target->getPosition(), bot.currentPos) <= 7) {
			c.targetInView = true;
		} else {
			int32_t bestD = INT32_MAX;
			for (const auto &m : Spectators().find<Monster>(bot.currentPos, false, 7, 7, 5, 5)) {
				if (!m || m->getPosition().z != bot.currentPos.z || !isPerchtPrey(m)) {
					continue;
				}
				const int32_t dd = evCheb(m->getPosition(), bot.currentPos);
				if (dd < bestD) {
					bestD = dd;
					target = m;
				}
			}
			c.targetInView = bestD != INT32_MAX;
		}
		if (c.targetInView && target) {
			s_ev.mwcTarget[bot.guid] = target->getName();
		}
	} else if (run.ev == EventId::STAMPEDE || run.ev == EventId::FURY_GATES) {
		// Stampede: the nearest Terrified Elephant in view on the strip. Fury Gates: the nearest monster
		// (no one's summon) in view inside the dungeon. The one being fought keeps priority while alive.
		if (targetAlive && target->getPosition().z == bot.currentPos.z && evCheb(target->getPosition(), bot.currentPos) <= 7) {
			c.targetInView = true;
		} else {
			int32_t bestD = INT32_MAX;
			for (const auto &m : Spectators().find<Monster>(bot.currentPos, false, 7, 7, 5, 5)) {
				if (!m || m->isRemoved() || m->getHealth() <= 0 || m->getPosition().z != bot.currentPos.z) {
					continue;
				}
				const bool prey = run.ev == EventId::STAMPEDE ? (lower(m->getName()) == kElephantName && kStampedeSite.region.contains(toPt(m->getPosition())))
				                                              : isFuryPrey(m);
				if (!prey) {
					continue;
				}
				const int32_t dd = evCheb(m->getPosition(), bot.currentPos);
				if (dd < bestD) {
					bestD = dd;
					target = m;
				}
			}
			c.targetInView = bestD != INT32_MAX;
		}
		if (c.targetInView && target) {
			s_ev.mwcTarget[bot.guid] = target->getName();
		}
	} else if (run.ev == EventId::GRYNCH) {
		// #59: the goblin it fights keeps priority while it is in view, for GY_CHASE_MS (they flee with strong
		// haste: a melee bot can chase one across the city for ever). Else the goblin in view nearest to the
		// bot, fewer event bots already on it first. Given-up goblins are skipped for the rest of the run.
		const auto skipped = [&run](uint32_t id) { return std::find(run.gySkip.begin(), run.gySkip.end(), id) != run.gySkip.end(); };
		if (targetAlive && run.targetId != run.gyTargetId) {
			run.gyTargetId = run.targetId;
			run.gyTargetMs = now;
		}
		if (targetAlive && run.gyTargetMs != 0 && now - run.gyTargetMs > GY_CHASE_MS) {
			run.gySkip.push_back(run.targetId);
			run.gyGiveups++;
			s_xmas.giveups++;
			botlog::debug("[EVENT] grynch giveup bot='{}' guid={} goblin={} chaseSec={} dist={} goblinAt=({},{},{}) at=({},{},{}) vocBit={}", bot.name, bot.guid,
			                run.targetId, (now - run.gyTargetMs) / 1000, evCheb(target->getPosition(), bot.currentPos), target->getPosition().x, target->getPosition().y,
			                target->getPosition().z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, huntVocBit(getBaseVocation(bot.vocationId)));
			eventStopAttack(bot, player);
			run.targetId = 0;
			run.gyTargetId = 0;
			run.gyTargetMs = 0;
			run.engaged = false;
			target = nullptr;
		}
		const bool tAlive = target && !target->isRemoved() && target->getHealth() > 0;
		if (tAlive && target->getPosition().z == bot.currentPos.z && evCheb(target->getPosition(), bot.currentPos) <= 7) {
			c.targetInView = true;
		} else {
			int32_t bestS = INT32_MAX;
			for (const auto &m : Spectators().find<Monster>(bot.currentPos, false, 7, 7, 5, 5)) {
				if (!isGoblin(m) || m->getPosition().z != bot.currentPos.z || skipped(m->getID())) {
					continue;
				}
				int32_t onIt = 0;
				for (const auto &[g, r] : eventRuns_) {
					onIt += (g != bot.guid && r.ev == EventId::GRYNCH && r.targetId == m->getID()) ? 1 : 0;
				}
				const int32_t sc = evCheb(m->getPosition(), bot.currentPos) + 3 * onIt;
				if (sc < bestS) {
					bestS = sc;
					target = m;
				}
			}
			c.targetInView = bestS != INT32_MAX;
		}
		const auto &gc = s_xmas.city[std::min<size_t>(run.site, GY_CITIES - 1)];
		for (const auto id : gc.ids) {
			if (!skipped(id)) {
				c.goblinKnown = true;
				break;
			}
		}
	} else {
		std::shared_ptr<Creature> pk = s_ev.pumpkinId ? g_game().getCreatureByID(s_ev.pumpkinId) : nullptr;
		c.targetInView = pk && !pk->isRemoved() && pk->getHealth() > 0 && pk->getPosition().z == bot.currentPos.z && evCheb(pk->getPosition(), bot.currentPos) <= 7;
		c.targetGone = s_ev.pumpkinId == 0;
		c.searchLeftMs = run.searchUntilMs - now;
		if (c.targetInView) {
			target = pk;
		}
	}

	const auto d = botevent::decide(botevent::strategyFor(run.ev, run.stage), c);
	if (run.lastAct != botevent::actName(d.act)) {
		run.lastAct = botevent::actName(d.act);
		castLog(bot, fmt::format("EVENT: {} ({})", run.lastAct, d.why));
		if (d.act != Act::WAIT) {
			botlog::debug("[EVENT] act bot='{}' guid={} ev={} act={} why={} hp={}% bites={}/{} cd={}s held={} at=({},{},{})", bot.name, bot.guid,
			                botevent::eventName(run.ev), run.lastAct, d.why, c.hpPct, c.bitesThisWindow, c.maxBites, c.biteCooldownLeftSec,
			                c.substancesHeld, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		}
	}

	auto approach = [&](const Position &goal, int32_t dist) {
		if (goal.z == bot.currentPos.z && evCheb(goal, bot.currentPos) <= 10) {
			if (player->listWalkDir.empty()) {
				goTo(bot, goal, dist);
			}
		} else {
			eventWalkTo(bot, run, goal);
		}
	};

	// Close a baker dialog: count what the baker took. Also run when the decision moves on mid-dialog
	// (the baker took everything at "substance", so held hit 0 and the strategy went back to patrol):
	// a dialog left at step 2 was "finished" later, far from the baker, as a refusal (debug run 4).
	auto finishDeliver = [&]() {
		const int32_t held = static_cast<int32_t>(player->getItemTypeCount(kSubstance));
		const int32_t gave = std::max(0, run.heldBeforeTalk - held);
		run.delivered += gave;
		s_ev.delivered += static_cast<uint64_t>(gave);
		run.biteTries = gave > 0 ? 0 : run.biteTries + 1; // stage 1 reuses the counter for refused deliveries
		botlog::debug("[EVENT] deliver bot='{}' guid={} gave={} held={} worldSubstances={} refused={}", bot.name, bot.guid, gave, held,
		                s_ev.substances, run.biteTries);
		run.talkStep = 0;
	};
	if (run.talkStep != 0 && d.act != Act::DELIVER) {
		finishDeliver();
	}

	switch (d.act) {
		case Act::WAIT:
			return true;
		case Act::LEAVE:
		case Act::RETREAT: {
			if (const auto lit = s_cakeLure.runs.find(bot.guid); lit != s_cakeLure.runs.end() && lit->second.phase != CakeLurePhase::NONE) {
				eventLureEnd(bot, run, false, d.why);
			}
			if (run.ev == EventId::CAKE && run.stage == 1 && std::strcmp(d.why, "lurer_cap") == 0) {
				s_cakeLure.city[std::min<uint8_t>(run.site, 4)].capLeaves++;
			}
			if (run.ev == EventId::WINTERLIGHT && d.act == Act::RETREAT) {
				s_ev.wlRetreats++;
			}
			eventStopAttack(bot, player);
			run.phase = Phase::LEAVE;
			run.lastAct = d.why;
			run.leaveTries = {};
			run.virtArriveMs = 0;
			botlog::debug("[EVENT] leave bot='{}' guid={} ev={} reason={} stayed={}s bites={} kills={} looted={} delivered={} hp={}% shield={}", bot.name,
			                bot.guid, botevent::eventName(run.ev), d.why, (now - run.arrivedMs) / 1000, run.bites, run.kills, run.looted,
			                run.delivered, c.hpPct, shielded ? 1 : 0);
			return true;
		}
		case Act::EAT: {
			const auto item = edibleItemAt(run.cakePos);
			if (!item) {
				run.cakePos = {};
				return true;
			}
			const int32_t before = std::max(0, player->getStorageValue(ST_BITES));
			const int32_t winBefore = player->getStorageValue(ST_WINSTART);
			g_actions().useItem(player, run.cakePos, 0, item, false);
			const int32_t after = std::max(0, player->getStorageValue(ST_BITES));
			const bool bit = after > before || player->getStorageValue(ST_WINSTART) != winBefore;
			if (bit) {
				run.bites++;
				s_ev.bites++;
				run.cakePos = {};
				botlog::debug("[EVENT] bite bot='{}' guid={} n={} window={}/{} layer={} progress={}", bot.name, bot.guid, run.bites, after,
				                MAX_BITES, s_ev.cakeLayer, s_ev.cakeProgress + 1);
			} else {
				s_ev.biteMiss++;
				if (++run.biteTries >= 3) {
					run.cakePos = {};
					run.biteTries = 0;
				}
			}
			run.nextActMs = now + uniform_random(800, 1600);
			return true;
		}
		case Act::WALK_TO_CAKE:
			approach(run.cakePos, 1);
			return true;
		case Act::ATTACK: {
			const auto t = run.ev == EventId::CAKE ? golem : target;
			if (t) {
				eventAttack(bot, run, player, t);
			}
			if (run.ev == EventId::GRYNCH) {
				run.gyGoalId = 0; // #59: time spent fighting is not time spent failing to reach the search goal
			}
			return true;
		}
		case Act::SEARCH: {
			if (run.ev == EventId::GRYNCH) {
				// #59: walk to the nearest known goblin of the city (the 3 s scan, any floor of the raid box: a floor
				// away counts as 20 tiles). One the bot has walked to for GY_GOAL_MS without seeing it is given up
				// (a goblin on a tile behind a fence or a locked door: christmas.lua lands them at random tiles).
				const auto &gc = s_xmas.city[std::min<size_t>(run.site, GY_CITIES - 1)];
				int32_t best = -1, bestW = INT32_MAX;
				Position bestPos;
				for (size_t k = 0; k < gc.ids.size(); ++k) {
					if (std::find(run.gySkip.begin(), run.gySkip.end(), gc.ids[k]) != run.gySkip.end()) {
						continue;
					}
					// The scan is up to 3 s old: a goblin killed since (debug arm 3: by this very bot, then
					// counted `unreachable` one tick after its kill) is no goal.
					const auto gcr = g_game().getCreatureByID(gc.ids[k]);
					if (!isGoblin(gcr)) {
						continue;
					}
					const Position gp = gcr->getPosition(); // where it is now, not at the scan
					const int32_t w = evCheb(gp, bot.currentPos) + 20 * std::abs(static_cast<int32_t>(gp.z) - static_cast<int32_t>(bot.currentPos.z));
					if (w < bestW) {
						bestW = w;
						best = static_cast<int32_t>(k);
						bestPos = gp;
					}
				}
				if (best < 0) {
					return true;
				}
				const uint32_t gid = gc.ids[static_cast<size_t>(best)];
				const Position goal = bestPos;
				if (gid != run.gyGoalId) {
					run.gyGoalId = gid;
					run.gyGoalMs = now;
				} else if (now - run.gyGoalMs > GY_GOAL_MS) {
					run.gySkip.push_back(gid);
					s_xmas.unreachable++;
					s_xmas.city[std::min<size_t>(run.site, GY_CITIES - 1)].stranded.insert(gid);
					botlog::debug("[EVENT] grynch unreachable bot='{}' guid={} goblin={} goblinAt=({},{},{}) at=({},{},{}) walkSec={}", bot.name, bot.guid, gid, goal.x,
					                goal.y, goal.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, (now - run.gyGoalMs) / 1000);
					run.gyGoalId = 0;
					return true;
				}
				if (now >= run.nextWalkMs || evCheb(goal, run.walkGoal) > 4 || goal.z != run.walkGoal.z) {
					run.nextWalkMs = now + 4000;
					run.walkGoal = goal;
					approach(goal, 1);
				}
				return true;
			}
			Position goal = s_ev.pumpkinId ? s_ev.pumpkinPos : kPumpkinSpawns[run.patrolIdx % 3];
			if (!s_ev.pumpkinId && evCheb(goal, bot.currentPos) <= 3) {
				run.patrolIdx++;
				goal = kPumpkinSpawns[run.patrolIdx % 3];
			}
			if (now >= run.nextWalkMs || evCheb(goal, run.walkGoal) > 4) {
				run.nextWalkMs = now + 8000;
				run.walkGoal = goal;
				approach(goal, 3);
			}
			return true;
		}
		case Act::LOOT: {
			if (evCheb(run.corpsePos, bot.currentPos) > 1 || run.corpsePos.z != bot.currentPos.z) {
				approach(run.corpsePos, 1);
				return true;
			}
			std::shared_ptr<Item> sub;
			if (const auto corpse = substanceCorpse(run.corpsePos, &sub); corpse && sub) {
				const uint32_t n = sub->getItemCount();
				const auto rv = g_game().internalMoveItem(corpse, player, INDEX_WHEREEVER, sub, n, nullptr, 0, player);
				if (rv == RETURNVALUE_NOERROR) {
					run.looted += static_cast<int32_t>(n);
					s_ev.looted += n;
					botlog::debug("[EVENT] loot bot='{}' guid={} substance={} held={}", bot.name, bot.guid, n,
					                player->getItemTypeCount(kSubstance));
				} else {
					run.corpseUntilMs = 0;
				}
			}
			return true;
		}
		case Act::DELIVER: {
			if (run.stage != 1 || !site) {
				return true;
			}
			const Position baker = kRaid[std::min<uint8_t>(run.site, 4)].baker;
			if (run.talkStep == 0 && (evCheb(baker, bot.currentPos) > 2 || baker.z != bot.currentPos.z)) {
				approach(baker, 1);
				return true;
			}
			// The baker's own dialog (npc/*_the_baker.lua): "hi", then "substance" hands them all over.
			if (run.talkStep == 0) {
				run.heldBeforeTalk = static_cast<int32_t>(player->getItemTypeCount(kSubstance));
				botSayLocal(player, "hi");
				run.talkStep = 1;
				run.nextActMs = now + 2000;
			} else if (run.talkStep == 1) {
				botSayToNpc(player, "substance");
				run.talkStep = 2;
				run.nextActMs = now + 2500;
			} else {
				finishDeliver();
				botSayToNpc(player, "bye");
				run.nextActMs = now + 3000;
			}
			return true;
		}
		case Act::PATROL: {
			if (run.ev == EventId::GRYNCH) {
				// #59: no goblin known (between two waves): wait about the city's centre for the next one.
				const Position stand = toPos(kGrynch[std::min<size_t>(run.site, GY_CITIES - 1)].site.stand);
				if (now >= run.nextWalkMs && (stand.z != bot.currentPos.z || evCheb(stand, bot.currentPos) > 6)) {
					run.nextWalkMs = now + 10000;
					approach(stand, 3);
				}
				return true;
			}
			if (run.ev == EventId::STAMPEDE || run.ev == EventId::FURY_GATES) {
				// Stampede: three open spots along the strip. Fury Gates: four rooms of the lower floor.
				const bool st = run.ev == EventId::STAMPEDE;
				const size_t n = st ? 3 : 4;
				// crystal #88: every Fury patrol room is on z14; a bot back on z13 takes the hole as a step.
				if (!st && bot.currentPos.z == kFuryHole.z && eventFuryFloorStep(bot, run, true)) {
					return true;
				}
				Position goal = st ? kStampedePatrol[run.patrolIdx % n] : kFuryPatrol[run.patrolIdx % n];
				if (goal.z == bot.currentPos.z && evCheb(goal, bot.currentPos) <= 2) {
					run.patrolIdx++;
					goal = st ? kStampedePatrol[run.patrolIdx % n] : kFuryPatrol[run.patrolIdx % n];
				}
				if (now >= run.nextWalkMs) {
					run.nextWalkMs = now + uniform_random(6000, 12000);
					approach(goal, 2);
				}
				return true;
			}
			if (run.ev == EventId::WINTERLIGHT) {
				// The island's surface in turn (the z7 spawn areas of island-monster.xml); a short random dwell
				// between walks, as the other hunts do.
				Position goal = kWlPatrol[run.patrolIdx % WL_PATROL_N];
				if (goal.z == bot.currentPos.z && evCheb(goal, bot.currentPos) <= 2) {
					run.patrolIdx++;
					goal = kWlPatrol[run.patrolIdx % WL_PATROL_N];
				}
				if (now >= run.nextWalkMs) {
					run.nextWalkMs = now + uniform_random(6000, 12000);
					approach(goal, 2);
				}
				return true;
			}
			if (run.ev == EventId::FULL_MOON) {
				// The island's open ground in turn; the werecreatures respawn on it (grimvale_respawn_event.lua).
				Position goal = kGrimPatrol[run.patrolIdx % 3];
				if (goal.z == bot.currentPos.z && evCheb(goal, bot.currentPos) <= 2) {
					run.patrolIdx++;
					goal = kGrimPatrol[run.patrolIdx % 3];
				}
				if (now >= run.nextWalkMs) {
					run.nextWalkMs = now + uniform_random(6000, 12000);
					approach(goal, 2);
				}
				return true;
			}
			const auto &rc = kRaid[std::min<uint8_t>(run.site, 4)];
			Position goal = rc.spots[run.patrolIdx % 2];
			if (evCheb(goal, bot.currentPos) <= 3) {
				run.patrolIdx++;
				goal = rc.spots[run.patrolIdx % 2];
			}
			// Golems left in the city: walk towards the nearest one instead of the raid spots
			// (they wander off the spots, and a lurer drags them to the machine).
			// v3 (#31): a lurer heads for the golem nearest the machine as much as nearest to itself
			// (the pick's weighting: walk cost to the machine counts like distance).
			int32_t nearD = INT32_MAX, bestW = INT32_MAX;
			const bool lurerWalk = c.lureRole && run.ev == EventId::CAKE && run.stage == 1;
			const size_t pci = std::min<uint8_t>(run.site, 4);
			const auto *pf = lurerWalk ? &lureField(pci, now) : nullptr;
			for (const auto &gp : s_cakeLure.city[pci].golemPos) {
				const int32_t dd = evCheb(gp, bot.currentPos);
				if (gp.z != bot.currentPos.z || dd <= 4) {
					continue;
				}
				int32_t w = dd * 10;
				if (pf) {
					const uint16_t v = pf->at(toPt(gp));
					w += v == botevent::cake::FIELD_INF ? 100000 : v;
				}
				if (w < bestW) {
					bestW = w;
					nearD = dd;
					goal = gp;
				}
			}
			if (now >= run.nextWalkMs) {
				run.nextWalkMs = now + (nearD != INT32_MAX ? 4000 : 10000);
				approach(goal, 3);
			}
			return true;
		}
		case Act::LURE:
			eventLure(bot, run, player);
			if (s_cakeLure.runs[bot.guid].phase != CakeLurePhase::NONE) {
				run.nextActMs = now + 300; // the golem's pace is watched closer than the 500 ms cadence
			}
			return true;
		case Act::MARK_STEP:
		case Act::MARK_TALK:
		case Act::MARK_GO:
			return true; // stage 3 only (eventMarkPerform)
		case Act::SWITCH_CITY:
			if (!eventSwitchCity(bot, run, d.why) && std::strcmp(d.why, "lurer_cap") == 0) {
				// No city took it after all (slots filled in the 3 s since the count): end the run.
				s_cakeLure.city[std::min<uint8_t>(run.site, 4)].capLeaves++;
				eventStopAttack(bot, player);
				run.phase = Phase::LEAVE;
				run.lastAct = "lurer_cap";
				run.leaveTries = {};
				run.virtArriveMs = 0;
				botlog::debug("[EVENT] leave bot='{}' guid={} ev=cake reason=lurer_cap stayed={}s kills={} looted={} delivered={} hp={}% (no city to switch to)",
				                bot.name, bot.guid, (now - run.arrivedMs) / 1000, run.kills, run.looted, run.delivered, c.hpPct);
			}
			return true;
	}
	return true;
}

// =============================================================================================
// A Piece of Cake stage 1: city choice and the lure machine
// =============================================================================================

uint32_t BotEngine::eventLureGolemOf(uint32_t guid) const {
	const auto it = s_cakeLure.runs.find(guid);
	return it != s_cakeLure.runs.end() && it->second.phase != CakeLurePhase::NONE ? it->second.golemId : 0;
}

int32_t BotEngine::eventPickCakeCity(const BotState &bot, int32_t exclude, bool needLureSlot) const {
	botevent::cake::CityIn in[5];
	for (size_t i = 0; i < 5; ++i) {
		in[i].live = s_ev.golems[i];
		if (needLureSlot) {
			const auto &oc = s_cakeLure.city[i];
			if (botevent::cake::lurerCap(s_ev.golems[i]) - oc.lurers - oc.incoming <= 0) {
				in[i].live = 0; // no lurer slot left there
			}
		}
		// Trip: the planner walk's ~0.4 s per tile, plus a boat/carpet ride from another town.
		const auto &site = kRaid[i].site;
		const int32_t tiles = evCheb(bot.currentPos, toPos(site.stand));
		const bool here = site.region.contains(toPt(bot.currentPos)) || bot.townId == site.townId;
		in[i].etaSec = static_cast<int32_t>(botevent::virtualEtaMs(here ? tiles : std::min(tiles, 300), here ? 0 : 1) / 1000);
	}
	for (const auto &[g, r] : eventRuns_) {
		if (g != bot.guid && r.ev == EventId::CAKE && r.stage == 1) {
			in[std::min<uint8_t>(r.site, 4)].crowd++;
		}
	}
	return botevent::cake::pickCity(in, 5, exclude, static_cast<uint64_t>(uniform_random(0, INT32_MAX - 1)));
}

bool BotEngine::eventSwitchCity(BotState &bot, EventRun &run, const char* why) {
	const int32_t from = run.site;
	if (s_cakeLure.runs[bot.guid].cityHops >= LURE_MAX_HOPS) {
		return false;
	}
	const bool capMove = std::strcmp(why, "lurer_cap") == 0;
	const int32_t to = eventPickCakeCity(bot, from, capMove);
	if (to < 0) {
		return false;
	}
	s_cakeLure.runs[bot.guid].cityHops++;
	if (capMove) {
		s_cakeLure.city[std::min(from, 4)].capMoves++;
	}
	if (s_cakeLure.runs.count(bot.guid) && s_cakeLure.runs[bot.guid].phase != CakeLurePhase::NONE) {
		eventLureEnd(bot, run, false, "city_switch");
	}
	if (const auto player = bot.getPlayer()) {
		eventStopAttack(bot, player);
	}
	run.targetId = 0;
	s_cakeLure.city[std::min(from, 4)].switchesOut++;
	s_cakeLure.switches++;
	run.site = static_cast<uint8_t>(to);
	run.phase = Phase::APPROACH;
	run.tries = {};
	run.leg = Leg::STUCK;
	run.virtArriveMs = 0;
	run.lastAct.clear();
	if (auto &L = s_cakeLure.runs[bot.guid]; !L.roleForced) {
		L.roleSet = false; // the role is chosen again in the new city; a test-forced role (`event role`) is kept
	} else {
		botlog::debug("[EVENT] role bot='{}' guid={} city='{}' role={} why=forced_kept", bot.name, bot.guid, kRaid[to].site.name, botevent::cake::roleName(L.role));
	}
	botlog::debug("[EVENT] switch bot='{}' guid={} ev=cake from='{}' to='{}' why={} hop={} golems={},{},{},{},{} virt={}", bot.name, bot.guid,
	                kRaid[std::min(from, 4)].site.name, kRaid[to].site.name, why, s_cakeLure.runs[bot.guid].cityHops, s_ev.golems[0], s_ev.golems[1],
	                s_ev.golems[2], s_ev.golems[3], s_ev.golems[4], run.virt ? 1 : 0);
	castLog(bot, fmt::format("EVENT: no golems left here, going to {}", kRaid[to].site.name));
	return true;
}

bool BotEngine::eventLureBusy(uint32_t guid) const {
	const auto lit = s_cakeLure.runs.find(guid);
	return lit != s_cakeLure.runs.end() && lit->second.phase != CakeLurePhase::NONE;
}

bool BotEngine::eventHoldsPlace(uint32_t guid) const {
	const auto lit = s_cakeLure.runs.find(guid);
	if (lit == s_cakeLure.runs.end() || lit->second.phase == CakeLurePhase::NONE) {
		return false;
	}
	const auto rit = eventRuns_.find(guid);
	s_cakeLure.city[rit != eventRuns_.end() ? std::min<uint8_t>(rit->second.site, 4) : 0].yieldRefused++;
	return true;
}

void BotEngine::eventLureEnd(BotState &bot, EventRun &run, bool success, const char* reason) {
	auto &L = s_cakeLure.runs[bot.guid];
	const size_t ci = std::min<uint8_t>(run.site, 4);
	auto &cl = s_cakeLure.city[ci];
	const int64_t now = OTSYS_TIME();
	const auto &field = cl.field;
	if (success) {
		L.lures++;
		cl.success++;
		cl.luredSince++;
	} else {
		L.fails++;
		cl.failed++;
		cl.fails[reason]++;
		if (L.golemId != 0) {
			L.skip.push_back(L.golemId);
		}
	}
	botlog::debug("[EVENT] lure {} bot='{}' guid={} city='{}' reason={} sec={} phase={} golem={} golemAt=({},{},{}) golemField={} bot=({},{},{}) "
	                "stand=({},{},{}) via=({},{},{}) moves={} kv={}->{} lures={} fails={}",
	                success ? "success" : "fail", bot.name, bot.guid, kRaid[ci].site.name, reason, L.startMs ? (now - L.startMs) / 1000 : 0,
	                cakeLurePhaseName(L.phase), L.golemId, L.golemPos.x, L.golemPos.y, L.golemPos.z, field.at(toPt(L.golemPos)), bot.currentPos.x,
	                bot.currentPos.y, bot.currentPos.z, L.stand.x, L.stand.y, L.stand.z, L.via.x, L.via.y, L.via.z, L.planMoves, L.kvAtStart,
	                static_cast<int32_t>(botcompat::kvNumber("a_piece_of_cake", "golemsLured", 0)), L.lures, L.fails);
	castLog(bot, fmt::format("EVENT: lure {} ({})", success ? "done" : "failed", reason));
	s_cakeLure.claim.erase(L.golemId);
	L.phase = CakeLurePhase::NONE;
	L.golemId = 0;
	L.stand = L.via = L.planFor = {};
	L.planMoves = 0;
	L.startMs = 0;
	L.boxedLogged = false;
	L.lastHpPct = 100;
	// Too many lurers for what is left: back to killing (re-balanced on the next decision).
	(void)run;
}

void BotEngine::eventLure(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player) {
	if (!player) {
		return;
	}
	const int64_t now = OTSYS_TIME();
	const size_t ci = std::min<uint8_t>(run.site, 4);
	auto &cl = s_cakeLure.city[ci];
	auto &L = s_cakeLure.runs[bot.guid];
	const auto &field = lureField(ci, now);
	const uint32_t selfId = player->getID();
	std::vector<botevent::Pt> goals;
	for (const auto &p : cl.machine) {
		goals.push_back(toPt(p));
	}
	// The bot never parks ON an extraction tile while walking (it would take the golem's tile: a
	// debug-arm deadlock, two bots on the Carlin machine with golems on both sides). Only a planned
	// stand may be the second tile of the pair.
	auto stand = [&](botevent::Pt p) {
		return std::find(cl.machine.begin(), cl.machine.end(), toPos(p)) == cl.machine.end() && lurerStand(toPos(p), selfId, L.golemId);
	};
	auto standPlan = [&](botevent::Pt p) { return lurerStand(toPos(p), selfId, L.golemId); };
	auto stepTo = [&](const Position &to) {
		if (to.z != bot.currentPos.z || evCheb(to, bot.currentPos) != 1) {
			return false;
		}
		botStartAutoWalk(bot, player, { getDirectionTo(bot.currentPos, to, false) });
		return true;
	};
	bool walking = !player->listWalkDir.empty();
	auto mark = [&](const char* kind) { // v4 (#31): the last move the lure made, for `lure lostwhy`
		L.lastMove = kind;
		L.lastMoveMs = now;
		L.walkStartDist = evCheb(L.golemPos, bot.currentPos);
	};
	// #31 creature push: drag the monster on `cell` (next to the bot) aside, never the bot's own golem
	// and never onto `goal` or an extraction tile. True when a push was sent or is still in flight.
	auto lurePush = [&](const Position &cell, const Position &goal, const char* why) {
		if (cell.z != bot.currentPos.z || evCheb(cell, bot.currentPos) != 1) {
			return false;
		}
		std::vector<Position> keep(cl.machine.begin(), cl.machine.end());
		keep.push_back(goal);
		keep.push_back(L.golemPos);
		const auto r = pushBlockingCreature(bot, player, cell, keep, L.golemId, why);
		if (r == CreaturePush::ISSUED) {
			cl.pushes++;
			mark("push");
			if (!L.pushLogged) {
				L.pushLogged = true;
				botlog::debug("[EVENT] lure push bot='{}' guid={} city='{}' golem={} at=({},{},{}) cell=({},{},{}) why={}", bot.name, bot.guid,
				                kRaid[ci].site.name, L.golemId, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, cell.x, cell.y, cell.z, why);
			}
			return true;
		}
		return r == CreaturePush::WAIT && s_creaturePushPending.contains(bot.guid);
	};
	// #31 unbox: a monster (not our golem) on a neighbour tile keeps the bot in. Candidates nearest to
	// `toward` (or lowest on the field when toward is unset). First drag a pushable one aside; when none can
	// be pushed, hit a city critter (rat, dog, cat: never a golem, player, NPC or player summon) with a plain
	// auto-attack until it dies. No spell: an area spell would touch the golems. True = acting on it.
	auto unbox = [&](const Position &toward, const char* why) {
		if (L.clearId != 0) {
			return true;
		}
		struct C {
			Position p;
			int32_t k;
		};
		std::vector<C> cs;
		for (int32_t dy = -1; dy <= 1; ++dy) {
			for (int32_t dx = -1; dx <= 1; ++dx) {
				if (dx == 0 && dy == 0) {
					continue;
				}
				const Position np(static_cast<uint16_t>(bot.currentPos.x + dx), static_cast<uint16_t>(bot.currentPos.y + dy), bot.currentPos.z);
				const uint16_t v = field.at(toPt(np));
				const auto t = g_game().map.getTile(np);
				if (v == botevent::cake::FIELD_INF || !t || t->getCreatureCount() != 1 || np == L.golemPos) {
					continue;
				}
				const auto tc = t->getTopCreature();
				if (!tc || !tc->getMonster() || tc->getID() == L.golemId) {
					continue;
				}
				cs.push_back({ np, toward.x != 0 ? evCheb(np, toward) : static_cast<int32_t>(v) });
			}
		}
		std::ranges::stable_sort(cs, {}, &C::k);
		for (const auto &c : cs) {
			if (lurePush(c.p, toward.x != 0 ? toward : c.p, why)) {
				return true;
			}
		}
		for (const auto &c : cs) {
			const auto t = g_game().map.getTile(c.p);
			const auto tc = t ? t->getTopCreature() : nullptr;
			const auto m = tc ? tc->getMonster() : nullptr;
			if (!m || isGolem(m) || m->isRemoved() || m->getHealth() <= 0 || m->isInGhostMode() || !m->isAttackable()) {
				continue;
			}
			if (const auto master = m->getMaster(); master && master->getPlayer()) {
				continue;
			}
			player->setAttackedCreature(m);
			player->setFollowCreature(nullptr);
			L.clearId = m->getID();
			L.clearMs = now;
			cl.clears++;
			mark("clear");
			botlog::debug("[EVENT] lure clear-blocker bot='{}' guid={} city='{}' monster='{}' id={} at=({},{},{}) bot=({},{},{}) golem={} why={} result=attack", bot.name, bot.guid,
			                kRaid[ci].site.name, m->getName(), m->getID(), c.p.x, c.p.y, c.p.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, L.golemId, why);
			return true;
		}
		return false;
	};
	// A critter being cleared: done when it died (or after 6 s); the auto-attack stops, the lure goes on.
	if (L.clearId != 0) {
		const auto cc = g_game().getCreatureByID(L.clearId);
		const bool dead = !cc || cc->isRemoved() || cc->getHealth() <= 0;
		if (dead || now - L.clearMs > 6000) {
			botlog::debug("[EVENT] lure clear-blocker bot='{}' guid={} city='{}' id={} result={} ms={}", bot.name, bot.guid, kRaid[ci].site.name, L.clearId,
			                dead ? "killed" : "timeout", now - L.clearMs);
			if (const auto at = player->getAttackedCreature(); at && at->getID() == L.clearId) {
				eventStopAttack(bot, player);
			}
			L.clearId = 0;
		}
	}
	if (bot.currentPos != L.stillPos) {
		L.stillPos = bot.currentPos;
		L.stillSinceMs = now;
	}
	// #10 aggro: get the golem to take this bot. With no target it takes the nearest creature that
	// moves in its view: close to 1 tile. Following someone else from 2+ tiles away, it switches
	// to an opponent that stands on its next step (Monster::onCreatureMove): go to that tile.
	auto showUp = [&](const std::shared_ptr<Creature> &g, int32_t distNow) {
		const auto m = g->getMonster();
		const auto t = m ? m->getAttackedCreature() : nullptr;
		botevent::Pt bt;
		if (t && t != player && botevent::cake::blockTile(toPt(g->getPosition()), toPt(t->getPosition()), bt) && lurerStand(toPos(bt), selfId, 0)) {
			const Position b = toPos(bt);
			if (bot.currentPos == b) {
				return;
			}
			if (!walking || L.via != b) {
				if (L.via != b) {
					cl.blockTries++;
				}
				L.via = b; // the aggro goal (reused: via is only set in DANCE)
				mark("showup");
				if (!stepTo(b)) {
					goTo(bot, b, 0);
				}
			}
			return;
		}
		if (distNow > 1 && !walking) {
			mark("showup");
			goTo(bot, g->getPosition(), 1);
		}
	};

	// ---- start: pick a golem ----
	if (L.phase == CakeLurePhase::NONE) {
		std::shared_ptr<Creature> best;
		int32_t bestScore = INT32_MAX;
		int32_t skippedCloser = 0;
		for (const auto &spec : Spectators().find<Monster>(bot.currentPos, false, LURE_PICK_RADIUS, LURE_PICK_RADIUS, LURE_PICK_RADIUS, LURE_PICK_RADIUS)) {
			if (!isGolem(spec) || spec->getPosition().z != bot.currentPos.z || s_cakeLure.claim.count(spec->getID())
			    || std::find(L.skip.begin(), L.skip.end(), spec->getID()) != L.skip.end()) {
				continue;
			}
			const uint16_t gf = field.at(toPt(spec->getPosition()));
			if (gf == botevent::cake::FIELD_INF) {
				continue;
			}
			// Not a golem a killer is already hitting.
			bool killerOn = false;
			for (const auto &[g, r] : eventRuns_) {
				if (g != bot.guid && r.targetId == spec->getID()) {
					killerOn = true;
					break;
				}
			}
			if (killerOn) {
				continue;
			}
			// Not a golem someone (any player or bot, on a run or not) is already beating down: at
			// scale those die before the drag ends (gone_before_aggro / golem_gone).
			if (spec->getHealth() * 100 < spec->getMaxHealth() * LURE_MIN_HP_PCT) {
				continue;
			}
			// v3 (#31): cake::pickScore. The walk cost to the machine weighs like distance, a far golem
			// pays extra, and a golem with another player within 1 tile (as near as the lurer will get;
			// it takes the nearest creature) is skipped unless it already hunts this bot.
			botevent::cake::PickIn pin;
			pin.dist = evCheb(spec->getPosition(), bot.currentPos);
			pin.field = gf;
			const auto t = spec->getAttackedCreature();
			if (!t) {
				pin.aim = botevent::cake::GolemAim::NONE;
			} else if (t == player) {
				pin.aim = botevent::cake::GolemAim::SELF;
			} else {
				// #10: on someone else. Next to it, the golem is fighting it and only a rare random
				// re-target (8 % per 4 s) would free it: skip (scale2: 246 no_aggro). Farther, the
				// bot can take it by standing on its next step (cake::blockTile).
				botevent::Pt bt;
				if (!botevent::cake::blockTile(toPt(spec->getPosition()), toPt(t->getPosition()), bt)) {
					pin.aim = botevent::cake::GolemAim::OTHER_ADJACENT;
				} else {
					pin.aim = lurerStand(toPos(bt), selfId, 0) ? botevent::cake::GolemAim::OTHER_BLOCKABLE : botevent::cake::GolemAim::OTHER_BLOCKED;
				}
			}
			for (const auto &pl : Spectators().find<Player>(spec->getPosition(), false, LURE_CROWD_RADIUS, LURE_CROWD_RADIUS, LURE_CROWD_RADIUS, LURE_CROWD_RADIUS)) {
				if (!pl || pl == player || pl->isRemoved() || pl->getPosition().z != spec->getPosition().z || pl->isInGhostMode()) {
					continue;
				}
				(evCheb(pl->getPosition(), spec->getPosition()) <= 1 ? pin.closer : pin.crowd)++;
			}
			const int32_t score = botevent::cake::pickScore(pin);
			if (score == botevent::cake::PICK_SKIP) {
				skippedCloser += pin.closer > 0 ? 1 : 0;
				continue;
			}
			if (score < bestScore) {
				bestScore = score;
				best = spec;
			}
		}
		cl.pickSkipCloser += static_cast<uint64_t>(skippedCloser);
		if (!best) {
			L.noCandSinceMs = L.noCandSinceMs ? L.noCandSinceMs : now; // every golem in reach is a killer's: counts toward the role flip
			return;
		}
		eventStopAttack(bot, player); // hold fire: a lurer never hits its golem
		run.targetId = 0;
		L.phase = CakeLurePhase::AGGRO;
		L.noCandSinceMs = 0;
		L.golemId = best->getID();
		L.golemPos = best->getPosition();
		L.startMs = L.phaseMs = L.progressMs = now;
		L.lostSinceMs = 0;
		L.bestField = field.at(toPt(L.golemPos));
		L.kvAtStart = static_cast<int32_t>(botcompat::kvNumber("a_piece_of_cake", "golemsLured", s_ev.golemsLured));
		L.nextLogMs = now + 10000;
		L.stand = L.via = L.planFor = {};
		lureTelemetryReset(L, "start", now, false, evCheb(L.golemPos, bot.currentPos));
		// v4 (#31): the patrol's autowalk (up to 10 tiles, towards another golem) would carry the bot
		// on while the lure waits for it to end (`walking`): drop it, the lure walks from here.
		if (player && !player->listWalkDir.empty()) { // v4 (#31): stop the autowalk where it stands (bot_combat's pattern)
			player->listWalkDir.clear();
			player->stopEventWalk();
		}
		s_cakeLure.claim[L.golemId] = bot.guid;
		cl.starts++;
		const auto t = best->getAttackedCreature();
		botlog::debug("[EVENT] lure start bot='{}' guid={} city='{}' golem={} at=({},{},{}) dist={} golemField={} botField={} target={} score={} skippedCloser={} share={}% machine=({},{},{})",
		                bot.name, bot.guid, kRaid[ci].site.name, L.golemId, L.golemPos.x, L.golemPos.y, L.golemPos.z, evCheb(L.golemPos, bot.currentPos),
		                L.bestField, field.at(toPt(bot.currentPos)), !t ? "none" : (t == player ? "self" : "other"), bestScore, skippedCloser, s_cakeLure.sharePct,
		                cl.machine.front().x, cl.machine.front().y, cl.machine.front().z);
		castLog(bot, "EVENT: luring a cake golem to the machine");
		return;
	}

	// ---- the golem on the hook ----
	const auto golem = g_game().getCreatureByID(L.golemId);
	if (!isGolem(golem)) {
		// Gone. Within 2 of the machine (last seen up to one tick stale) with the core's counter moved: lured.
		const int32_t kvNow = static_cast<int32_t>(botcompat::kvNumber("a_piece_of_cake", "golemsLured", s_ev.golemsLured));
		int32_t nearMachine = INT32_MAX;
		for (const auto &m : cl.machine) {
			nearMachine = std::min(nearMachine, evCheb(m, L.golemPos));
		}
		// v3 (#31): v2 had 28 `golem_gone` in DANCE with the counter moved, the golem last seen 3+
		// tiles off (seen up to a tick stale; a pack golem may also step in first). A killed golem
		// leaves its corpse on its last tile; an extracted one leaves nothing. No corpse, counter
		// moved, within 4 of the machine: extracted.
		const bool corpse = golemCorpseNear(L.golemPos);
		const bool lured = kvNow > L.kvAtStart && (nearMachine <= 2 || (!corpse && nearMachine <= 4));
		if (lured && nearMachine > 2) {
			cl.extractedFar++;
		}
		if (!lured && corpse) {
			cl.killed++;
		}
		botlog::debug("[EVENT] lure gone bot='{}' guid={} city='{}' golem={} at=({},{},{}) nearMachine={} corpse={} lastHp={}% kv={}->{} verdict={}", bot.name, bot.guid,
		                kRaid[ci].site.name, L.golemId, L.golemPos.x, L.golemPos.y, L.golemPos.z, nearMachine, corpse ? 1 : 0, L.lastHpPct, L.kvAtStart, kvNow,
		                lured ? (nearMachine > 2 ? "extracted_far" : "extracted") : (corpse ? "killed" : "vanished"));
		eventLureEnd(bot, run, lured, lured ? "extracted" : (L.phase == CakeLurePhase::AGGRO ? "gone_before_aggro" : (corpse ? "golem_killed" : "golem_gone")));
		return;
	}
	L.golemPos = golem->getPosition();
	L.lastHpPct = golem->getMaxHealth() > 0 ? golem->getHealth() * 100 / golem->getMaxHealth() : 100;
	const auto monster = golem->getMonster();
	const bool onUs = monster && monster->getAttackedCreature() == player;
	const int32_t dist = evCheb(L.golemPos, bot.currentPos);
	const uint16_t gf = field.at(toPt(L.golemPos));
	const uint16_t bf = field.at(toPt(bot.currentPos));
	if (gf != botevent::cake::FIELD_INF && gf < L.bestField) {
		L.bestField = gf;
		L.progressMs = now;
	}
	if (now >= L.nextLogMs) {
		L.nextLogMs = now + 10000;
		botlog::debug("[EVENT] lure progress bot='{}' guid={} city='{}' phase={} sec={} golem=({},{},{}) golemField={} botField={} dist={} onUs={} "
		                "stand=({},{},{}) moves={}",
		                bot.name, bot.guid, kRaid[ci].site.name, cakeLurePhaseName(L.phase), (now - L.startMs) / 1000, L.golemPos.x, L.golemPos.y,
		                L.golemPos.z, gf, bf, dist, onUs ? 1 : 0, L.stand.x, L.stand.y, L.stand.z, L.planMoves);
	}
	if (L.golemPos.z != bot.currentPos.z || dist > LURE_LOST_DIST) {
		// v4 (#31): say why. v3 had 41 `golem_lost` and only a guess at the cause.
		const int64_t gap = L.lastTickMs ? now - L.lastTickMs : (L.handoffMs ? now - L.handoffMs : 0);
		const int32_t botMoved = L.closeMs ? evCheb(bot.currentPos, L.closeBot) : -1;
		const int32_t golemMoved = L.closeMs ? evCheb(L.golemPos, L.closeGolem) : -1;
		std::string cause;
		if (L.golemPos.z != bot.currentPos.z) {
			cause = "floor";
		} else if (gap > LURE_UNTICK_MS) {
			cause = fmt::format("unticked_{}", L.untickWhy); // something else drove the bot (a walk leg, a fight)
		} else if (L.closeMs == 0) {
			cause = "never_close"; // the pair was never within LURE_CLOSE on this lure
		} else if (golemMoved > botMoved) {
			cause = "golem_walked";
		} else {
			const bool stale = walking && (std::strcmp(L.lastMove, "start") == 0 || std::strcmp(L.lastMove, "handoff") == 0);
			cause = fmt::format("lurer_{}", stale ? "stale_walk" : L.lastMove);
		}
		cl.lostWhy[cause]++;
		botlog::debug("[EVENT] lure lostwhy bot='{}' guid={} city='{}' golem={} cause={} phase={} sec={} dist={} lastMove={} moveAgo={}ms gap={}ms untick={} "
		                "handoffAgo={}ms closeAgo={}ms botMoved={} golemMoved={} walking={} onUs={} golemField={} botField={}",
		                bot.name, bot.guid, kRaid[ci].site.name, L.golemId, cause, cakeLurePhaseName(L.phase), (now - L.startMs) / 1000, dist, L.lastMove,
		                L.lastMoveMs ? now - L.lastMoveMs : -1, gap, L.untickWhy, L.handoffMs ? now - L.handoffMs : -1, L.closeMs ? now - L.closeMs : -1,
		                botMoved, golemMoved, walking ? 1 : 0, onUs ? 1 : 0, gf, bf);
		eventLureEnd(bot, run, false, "golem_lost");
		return;
	}
	L.lastTickMs = now;
	L.untickWhy = "none";
	// v4 (#31) leash: an autowalk that has taken the bot LURE_LEASH+ tiles from its golem and farther
	// than when it was issued stops (before run: 4 `lurer_showup` + 5 `never_close`, the path to a
	// block tile or round a crowd went 8-12 tiles the other way; also the patrol's leftover walk and
	// a long pass round the golem). The lure re-plans from where the bot stands.
	if (walking && dist >= LURE_LEASH && dist > L.walkStartDist && L.phase != CakeLurePhase::DANCE) {
		if (player && !player->listWalkDir.empty()) { // v4 (#31): stop the autowalk where it stands (bot_combat's pattern)
			player->listWalkDir.clear();
			player->stopEventWalk();
		}
		walking = false;
		cl.leashStops++;
		botlog::debug("[EVENT] lure leash bot='{}' guid={} city='{}' golem={} phase={} dist={} startDist={} lastMove={} moveAgo={}ms", bot.name, bot.guid,
		                kRaid[ci].site.name, L.golemId, cakeLurePhaseName(L.phase), dist, L.walkStartDist, L.lastMove, now - L.lastMoveMs);
		L.walkStartDist = dist; // a new walk from here is judged from here
	}
	if (dist <= LURE_CLOSE) {
		L.closeMs = now;
		L.closeBot = bot.currentPos;
		L.closeGolem = L.golemPos;
	}
	// #31 owner feedback (narrow passages): the golem on the hook fell behind or turned away, but other
	// golems of the pack follow the bot right here (a 1-2 tile street lets only a file through). Carry on
	// with the nearest follower instead of walking back for the old one (`back`) or re-aggroing it
	// (`showUp`): the old one is released, the lure never ends for it. True when switched.
	auto keepFollower = [&](const char* why) {
		if (L.phase != CakeLurePhase::DRAG) {
			return false;
		}
		std::shared_ptr<Creature> best;
		uint16_t bestF = botevent::cake::FIELD_INF;
		int32_t keep = 0;
		for (const auto &spec : Spectators().find<Monster>(bot.currentPos, false, 3, 3, 3, 3)) {
			const auto m = spec->getMonster();
			if (!isGolem(spec) || !m || m->getAttackedCreature() != player || spec->getPosition().z != bot.currentPos.z) {
				continue;
			}
			keep++;
			if (spec->getID() == L.golemId || evCheb(spec->getPosition(), bot.currentPos) > 2) {
				continue;
			}
			if (const auto c = s_cakeLure.claim.find(spec->getID()); c != s_cakeLure.claim.end() && c->second != bot.guid) {
				continue;
			}
			const uint16_t f = field.at(toPt(spec->getPosition()));
			if (f != botevent::cake::FIELD_INF && (!best || f < bestF)) {
				best = spec;
				bestF = f;
			}
		}
		if (!best) {
			return false;
		}
		// Street width across the walk at the bot: walkable golem tiles on the perpendicular line (+-2).
		const int32_t ax = std::abs(static_cast<int32_t>(L.golemPos.x) - static_cast<int32_t>(bot.currentPos.x));
		const int32_t ay = std::abs(static_cast<int32_t>(L.golemPos.y) - static_cast<int32_t>(bot.currentPos.y));
		int32_t width = 0;
		for (int32_t k = -2; k <= 2; ++k) {
			const Position wp(static_cast<uint16_t>(bot.currentPos.x + (ax >= ay ? 0 : k)), static_cast<uint16_t>(bot.currentPos.y + (ax >= ay ? k : 0)), bot.currentPos.z);
			width += golemWalkStatic(wp) ? 1 : 0;
		}
		const uint32_t oldId = L.golemId;
		const Position oldPos = L.golemPos;
		s_cakeLure.claim.erase(oldId);
		L.golemId = best->getID();
		L.golemPos = best->getPosition();
		s_cakeLure.claim[L.golemId] = bot.guid;
		L.progressMs = now;
		L.lostSinceMs = 0;
		L.bestField = bestF;
		lureTelemetryReset(L, "narrow", now, false, evCheb(L.golemPos, bot.currentPos));
		cl.narrow++;
		botlog::debug("[EVENT] lure narrow bot='{}' guid={} city='{}' why={} keep={} dropped=1 width={} old={} oldAt=({},{},{}) oldDist={} new={} newAt=({},{},{}) newField={}",
		                bot.name, bot.guid, kRaid[ci].site.name, why, keep, width, oldId, oldPos.x, oldPos.y, oldPos.z, evCheb(oldPos, bot.currentPos), L.golemId,
		                L.golemPos.x, L.golemPos.y, L.golemPos.z, bestF);
		return true;
	};

	if (L.phase == CakeLurePhase::AGGRO) {
		if (onUs) {
			const bool byBlock = L.via.x != 0 && bot.currentPos == L.via;
			cl.blockAggro += byBlock ? 1 : 0;
			L.phase = CakeLurePhase::DRAG;
			L.phaseMs = L.progressMs = now;
			cl.aggro++;
			botlog::debug("[EVENT] lure aggro bot='{}' guid={} city='{}' golem={} sec={} dist={} golemField={} how={}", bot.name, bot.guid, kRaid[ci].site.name,
			                L.golemId, (now - L.startMs) / 1000, dist, gf, byBlock ? "block" : "near");
			L.via = {};
		} else {
			if (now - L.phaseMs > LURE_AGGRO_MS) {
				eventLureEnd(bot, run, false, "no_aggro");
				return;
			}
			showUp(golem, dist);
			return;
		}
	}

	// Aggro lost (another player came nearer, or it lost the path): walk back into its view.
	if (!onUs) {
		const bool firstLost = L.lostSinceMs == 0;
		L.lostSinceMs = L.lostSinceMs ? L.lostSinceMs : now;
		// v3 (#31): who took it? An idle lurer of this city takes the golem over (it is on that bot
		// already: a lure in DRAG from the first tick); anyone else is logged by kind.
		const auto thief = monster ? monster->getAttackedCreature() : nullptr;
		const auto thiefPl = thief ? thief->getPlayer() : nullptr;
		const char* kind = !thief ? "none" : (!thiefPl ? "creature" : (!thiefPl->isBotPlayer() ? "player" : "bot"));
		uint32_t thiefGuid = thiefPl ? thiefPl->getGUID() : 0;
		const auto trun = thiefGuid ? eventRuns_.find(thiefGuid) : eventRuns_.end();
		if (trun != eventRuns_.end() && trun->second.ev == EventId::CAKE && trun->second.stage == 1) {
			const auto tl = s_cakeLure.runs.find(thiefGuid);
			const bool lurer = tl != s_cakeLure.runs.end() && tl->second.roleSet && tl->second.role == botevent::cake::Role::LURE;
			kind = !lurer ? "event_killer" : (tl->second.phase == CakeLurePhase::NONE ? "lurer_idle" : "lurer_busy");
			// v4 (#31): 28 of v3's 41 `golem_lost` were handoffs: the idle lurer the golem turned to was on
			// a patrol walk leg (eventLegInFlight), so its lure was not ticked for 8-21 s while the walk
			// carried it 13-72 tiles off. Take over only from next to the golem, never in a fight, and
			// stop the new lurer's walk so its first lure tick is the next one.
			const auto tIt = guidToIndex_.find(thiefGuid);
			BotState* tb = tIt != guidToIndex_.end() ? &bots_[tIt->second] : nullptr;
			const bool tFree = tb && tb->state != BotAIState::COMBAT && tb->state != BotAIState::FLEEING && tb->state != BotAIState::PK_ATTACK
				&& thief->getPosition().z == L.golemPos.z && evCheb(thief->getPosition(), L.golemPos) <= LURE_HANDOFF_DIST;
			if (lurer && tl->second.phase == CakeLurePhase::NONE && trun->second.site == run.site && trun->second.phase == Phase::PERFORM && !tFree && firstLost) {
				cl.handoffRefused++;
				botlog::debug("[EVENT] lure handoffRefused bot='{}' guid={} to={} city='{}' golem={} thiefDist={} thiefState={}", bot.name, bot.guid, thiefGuid,
				                kRaid[ci].site.name, L.golemId, evCheb(thief->getPosition(), L.golemPos), tb ? botStateName(tb->state) : "?");
			}
			if (lurer && tFree && tl->second.phase == CakeLurePhase::NONE && trun->second.site == run.site && trun->second.phase == Phase::PERFORM) {
				auto &T = tl->second;
				const uint32_t gid = L.golemId;
				cl.handoffs++;
				botlog::debug("[EVENT] lure handoff bot='{}' guid={} to={} city='{}' golem={} at=({},{},{}) golemField={} sec={}", bot.name, bot.guid, thiefGuid,
				                kRaid[ci].site.name, gid, L.golemPos.x, L.golemPos.y, L.golemPos.z, gf, (now - L.startMs) / 1000);
				cl.lostTo["handoff"]++;
				eventLureEnd(bot, run, false, "handoff"); // erases our claim and resets L
				T.phase = CakeLurePhase::DRAG;
				T.golemId = gid;
				T.golemPos = golem->getPosition();
				T.startMs = T.phaseMs = T.progressMs = now;
				T.lostSinceMs = T.noCandSinceMs = 0;
				T.bestField = gf;
				T.kvAtStart = static_cast<int32_t>(botcompat::kvNumber("a_piece_of_cake", "golemsLured", s_ev.golemsLured));
				T.nextLogMs = now + 10000;
				T.stand = T.via = T.planFor = {};
				lureTelemetryReset(T, "handoff", now, true, evCheb(T.golemPos, thief->getPosition()));
				if (trun->second.leg == Leg::WALK) {
					tb->hasWalkTarget = false;
					clearPlannerWalk(thiefGuid);
					trun->second.leg = Leg::STUCK;
					cl.legCuts++;
				}
				if (thiefPl && !thiefPl->listWalkDir.empty()) { // v4 (#31): stop the autowalk where it stands (bot_combat's pattern)
					thiefPl->listWalkDir.clear();
					thiefPl->stopEventWalk();
				}
				trun->second.nextActMs = 0;
				s_cakeLure.claim[gid] = thiefGuid;
				cl.starts++;
				cl.aggro++;
				trun->second.targetId = 0;
				return;
			}
		}
		if (keepFollower("lost_aggro")) {
			return;
		}
		if (firstLost) {
			L.lostKind = kind;
			L.lostThiefDist = thief ? evCheb(thief->getPosition(), L.golemPos) : -1;
		}
		if (now - L.lostSinceMs > LURE_LOST_MS) {
			cl.lostTo[L.lostKind]++;
			botlog::debug("[EVENT] lure lost bot='{}' guid={} city='{}' golem={} to={} thiefDist={} now={} dist={} golemField={} botField={}", bot.name, bot.guid,
			                kRaid[ci].site.name, L.golemId, L.lostKind, L.lostThiefDist, kind, dist, gf, bf);
			eventLureEnd(bot, run, false, "lost_aggro");
			return;
		}
		showUp(golem, dist);
		return;
	}
	L.lostSinceMs = 0;
	if (L.phase == CakeLurePhase::DRAG) {
		L.via = {};
	}

	if (L.phase == CakeLurePhase::DRAG) {
		if (now - L.progressMs > LURE_STALL_MS) {
			eventLureEnd(bot, run, false, "stalled");
			return;
		}
		int32_t toMachine = INT32_MAX;
		for (const auto &m : cl.machine) {
			toMachine = std::min(toMachine, evCheb(m, L.golemPos));
		}
		// One dance at a machine at a time: the corridor is two tiles wide and a second lurer there
		// blocks the first (debug arm: 4 dance timeouts in Carlin with two lurers). Wait short of it.
		bool danceTaken = false;
		for (const auto &[g, lr] : s_cakeLure.runs) {
			if (g != bot.guid && lr.phase == CakeLurePhase::DANCE) {
				const auto rit = eventRuns_.find(g);
				danceTaken = danceTaken || (rit != eventRuns_.end() && rit->second.site == run.site);
			}
		}
		if (danceTaken && bf != botevent::cake::FIELD_INF && bf <= LURE_DANCE_FIELD * 2) {
			L.progressMs = now; // waiting is not stalling
			return;
		}
		if (gf <= LURE_DANCE_FIELD || toMachine <= 4) {
			L.phase = CakeLurePhase::DANCE;
			L.phaseMs = now;
			botlog::debug("[EVENT] lure dance bot='{}' guid={} city='{}' golem=({},{},{}) golemField={} sec={}", bot.name, bot.guid, kRaid[ci].site.name,
			                L.golemPos.x, L.golemPos.y, L.golemPos.z, gf, (now - L.startMs) / 1000);
		} else {
			if (walking) {
				return;
			}
			// Keep 2-3 tiles ahead of the golem down the field: step when it is close, wait when it
			// falls behind, go back when it is about to lose us.
			// No progress for 12 s at 3-5 tiles: the golem has no path to us (its follow search is 100
			// nodes and the raid pack blocks it). Walk back next to it and start over from there.
			if ((dist >= 6 || (dist >= 3 && now - L.progressMs > 12000)) && keepFollower(dist >= 6 ? "fell_behind" : "no_progress")) {
				return;
			} else if ((dist >= 6 || (dist >= 3 && now - L.progressMs > 12000)) && now - L.stillSinceMs >= 3000 && unbox(L.golemPos, "lure_back")) {
				// #31 (owner screenshot, (32290,32868)): the way back to the golem is shut by a critter or a
				// pack: drag it aside or clear it instead of re-asking a path search that finds none for 86 s.
				return;
			} else if (dist >= 6 || (dist >= 3 && now - L.progressMs > 12000)) {
				mark("back");
				goTo(bot, L.golemPos, 1);
			} else if (dist <= botevent::cake::DRAG_STEP_DIST) {
				// v3 (#31): step on only while the golem is next to us (was <= 2): a golem following
				// from 2+ tiles takes anyone who stands on its next step.
				botevent::Pt nx;
				if (gf != botevent::cake::FIELD_INF && bf != botevent::cake::FIELD_INF && gf < bf
				    && botevent::cake::passTile(field, toPt(L.golemPos), toPt(bot.currentPos), stand, nx)) {
					// The golem stands between us and the machine: walk round it.
					cl.passes++;
					botlog::debug("[EVENT] lure pass bot='{}' guid={} city='{}' golem=({},{},{}) golemField={} botField={} to=({},{},{}) toField={}", bot.name, bot.guid,
					                kRaid[ci].site.name, L.golemPos.x, L.golemPos.y, L.golemPos.z, gf, bf, nx.x, nx.y, nx.z, field.at(nx));
					mark("pass");
					if (!stepTo(toPos(nx))) {
						// #31: the first step round the golem is taken by another (pushable) monster: drag it
						// aside as a player would, instead of re-asking a path search that finds none.
						const Position first(static_cast<uint16_t>(bot.currentPos.x + std::clamp(nx.x - static_cast<int32_t>(bot.currentPos.x), -1, 1)),
						                     static_cast<uint16_t>(bot.currentPos.y + std::clamp(nx.y - static_cast<int32_t>(bot.currentPos.y), -1, 1)), bot.currentPos.z);
						if (!lurePush(first, toPos(nx), "lure_pass")) {
							mark("pass_goto");
							goTo(bot, toPos(nx), 0);
						}
					}
				} else if (botevent::cake::downhill(field, toPt(bot.currentPos), stand, nx)) {
					mark("downhill");
					stepTo(toPos(nx));
				} else if (now - L.lastEscapeMs > 2500 && botevent::cake::escapeStep(field, toPt(bot.currentPos), stand, nx)) {
					// Boxed in by a pack: take the lowest free tile even uphill (camera arm: free=1 golems=6).
					L.lastEscapeMs = now;
					cl.escapes++;
					botlog::debug("[EVENT] lure escape bot='{}' guid={} city='{}' at=({},{},{}) botField={} golemField={} to=({},{},{}) toField={}", bot.name, bot.guid,
					                kRaid[ci].site.name, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, bf, gf, nx.x, nx.y, nx.z, field.at(nx));
					mark("escape");
					stepTo(toPos(nx));
				} else if (unbox(Position(), "lure_boxed")) {
					// #31: boxed in by a pack: a pushable golem on the way down the field was dragged aside.
				} else if (!L.boxedLogged) {
					L.boxedLogged = true;
					cl.boxed++;
					int32_t freeN = 0, golems = 0, players = 0, walls = 0;
					for (int32_t dy = -1; dy <= 1; ++dy) {
						for (int32_t dx = -1; dx <= 1; ++dx) {
							if (dx == 0 && dy == 0) {
								continue;
							}
							const Position np(static_cast<uint16_t>(bot.currentPos.x + dx), static_cast<uint16_t>(bot.currentPos.y + dy), bot.currentPos.z);
							if (!golemWalkStatic(np)) {
								walls++;
							} else if (lurerStand(np, selfId, 0)) {
								freeN++;
							} else {
								const auto tile = g_game().map.getTile(np);
								const auto top = tile ? tile->getTopCreature() : nullptr;
								(top && top->getMonster() ? golems : players)++;
							}
						}
					}
					botlog::debug("[EVENT] lure boxed bot='{}' guid={} city='{}' at=({},{},{}) botField={} golemField={} free={} golems={} players={} walls={}", bot.name,
					                bot.guid, kRaid[ci].site.name, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, bf, gf, freeN, golems, players, walls);
				}
			}
			return;
		}
	}

	// ---- DANCE: the last steps ----
	if (now - L.phaseMs > LURE_DANCE_MS) {
		eventLureEnd(bot, run, false, "dance_timeout");
		return;
	}
	int32_t toMachine = INT32_MAX;
	for (const auto &m : cl.machine) {
		toMachine = std::min(toMachine, evCheb(m, L.golemPos));
	}
	if (toMachine > 7) {
		L.phase = CakeLurePhase::DRAG; // it wandered off: drag it back
		L.phaseMs = now;
		return;
	}
	if (L.planFor != L.golemPos || L.stand.x == 0) {
		L.planFor = L.golemPos;
		const uint32_t gid = L.golemId;
		auto walkNow = [&](botevent::Pt p) { return golemWalkNow(toPos(p), gid, selfId); };
		const auto pick = botevent::cake::planStand(toPt(L.golemPos), toPt(bot.currentPos), goals, walkNow, standPlan, 3);
		if (pick.found) {
			L.stand = toPos(pick.stand);
			L.via = toPos(pick.via);
			L.planMoves = pick.moves;
		} else {
			L.stand = {};
			L.planMoves = 0;
			L.danceNoPlan++;
		}
	}
	if (walking) {
		return;
	}
	if (L.stand.x == 0) {
		// No stand works from here. On or next to the machine: cross to the tile within 2 of it that
		// is farthest from the golem (the golem then has to come over the machine); else keep the
		// golem coming down the field and plan again when it moves.
		int32_t toX = INT32_MAX;
		for (const auto &m : cl.machine) {
			toX = std::min(toX, evCheb(m, bot.currentPos));
		}
		if (toX <= 1) {
			Position bestP;
			int32_t bestD = -1;
			for (const auto &m : cl.machine) {
				for (int32_t dy = -2; dy <= 2; ++dy) {
					for (int32_t dx = -2; dx <= 2; ++dx) {
						const Position p(static_cast<uint16_t>(m.x + dx), static_cast<uint16_t>(m.y + dy), m.z);
						const int32_t gd = evCheb(p, L.golemPos);
						if (gd > bestD && stand(toPt(p))) {
							bestD = gd;
							bestP = p;
						}
					}
				}
			}
			if (bestD >= 2 && bestP != bot.currentPos) {
				goTo(bot, bestP, 0);
			}
		} else if (dist <= 2) {
			botevent::Pt nx;
			if (botevent::cake::downhill(field, toPt(bot.currentPos), stand, nx)) {
				stepTo(toPos(nx));
			}
		}
		return;
	}
	if (bot.currentPos != L.stand) {
		if (!stepTo(L.stand)) {
			goTo(bot, L.stand, 0);
		}
	}
}

// =============================================================================================
// A Piece of Cake stage 3: Brutus' mark errand (#30)
// =============================================================================================
// A quest route the way a player walks it (the official A Piece of Cake quest details, Rewards): Brutus
// "help" (if he is there yet), step on the cake base on the isle (the core puts the mark on the
// player), take it to one city's extraction machine and step on it (the core takes it off and
// counts the city), back to the isle, ... five cities, then Brutus' reward dialog. Every trip is an
// ordinary event leg (boat/carpet travel, the authored isle legs 2156/2157, planner walks); every
// step is a real step-in on the core's MoveEvent tiles; every word is said to the real NPC. The
// errand's progress is the core's (player KV) and is only read here, so a run cut short by its time,
// a death or hibernation leaves the bot exactly as far as a player would be.

bool BotEngine::eventMarkExitIsle(BotState &bot, EventRun &run) {
	auto &t = run.leaveTries;
	const Position legStart = toPos(kCakeBackLegStart);
	if ((bot.currentPos.z != legStart.z || evCheb(bot.currentPos, legStart) > 6) && t.walk < botevent::MAX_WALK_TRIES) {
		t.walk++;
		eventWalkTo(bot, run, legStart);
		run.phase = Phase::APPROACH;
		botlog::debug("[EVENT] leg bot='{}' guid={} ev=cake leg=walk-out to=({},{},{}) try={} why=mark to='{}'", bot.name, bot.guid, legStart.x, legStart.y,
		                legStart.z, t.walk, markSiteName(run.site));
		return true;
	}
	if (t.script < botevent::MAX_SCRIPT_TRIES && eventStartLeg(bot, run, Leg::SCRIPT, kCakeIsle, true)) {
		run.phase = Phase::APPROACH;
		return true;
	}
	return false;
}

bool BotEngine::eventMarkPerform(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player) {
	const int64_t now = OTSYS_TIME();
	const int64_t maxHp = player->getMaxHealth();
	const int32_t hpPct = maxHp > 0 ? static_cast<int32_t>(static_cast<int64_t>(player->getHealth()) * 100 / maxHp) : 100;
	const int32_t retreat = static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_RETREAT_HP_PCT));
	if (now < run.nextActMs && hpPct >= retreat) {
		return true;
	}
	run.nextActMs = now + 500;

	// The errand as the core has it: at once after the bot's own step or talk, else every 5 s.
	const auto e = errandRead(bot.guid, player, run.markDirty ? 0 : 5000);
	run.markDirty = false;
	// A step is counted when the core's state moves (never on the bot's own say-so).
	if (run.markKnown) {
		const int32_t tripSec = static_cast<int32_t>((now - run.markLegMs) / 1000);
		if (e.armed && !run.markArmedPrev) {
			s_ev.markIsle++;
			run.markSteps++;
			s_ev.markTripSec.push_back(tripSec);
			botlog::debug("[EVENT] mark step bot='{}' guid={} kind=isle tile=({},{},{}) visited={} tripSec={} tries={}", bot.name, bot.guid, bot.currentPos.x,
			                bot.currentPos.y, bot.currentPos.z, botevent::cake::markVisitedCount(e.visited), tripSec, run.markStepTries);
			castLog(bot, "EVENT: stepped on the cake base (mark on)");
			run.markStepTries = 0;
			run.markTile = {};
			run.markLegMs = now;
		}
		const uint8_t gained = static_cast<uint8_t>(e.visited & ~run.markVisitedPrev);
		for (int32_t i = 0; i < 5; ++i) {
			if (!((gained >> i) & 1)) {
				continue;
			}
			s_ev.markMachine++;
			s_ev.markCity[i]++;
			run.markSteps++;
			s_ev.markTripSec.push_back(tripSec);
			botlog::debug("[EVENT] mark step bot='{}' guid={} kind=machine city={} tile=({},{},{}) visited={}->{} ({}) tripSec={} tries={}", bot.name, bot.guid,
			                kMarkCity[i], bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, botevent::cake::markVisitedCount(run.markVisitedPrev),
			                botevent::cake::markVisitedCount(e.visited), markVisitedStr(e.visited), tripSec, run.markStepTries);
			castLog(bot, fmt::format("EVENT: {} machine fed ({}/5)", kMarkCity[i], botevent::cake::markVisitedCount(e.visited)));
			run.markStepTries = 0;
			run.markTile = {};
			run.markLegMs = now;
		}
	}
	run.markKnown = true;
	run.markArmedPrev = e.armed;
	run.markVisitedPrev = e.visited;

	botevent::Ctx c;
	int32_t stageNow = 0;
	c.active = eventActive(run.ev, &stageNow) && stageNow == 3;
	c.stage = 3;
	c.hpPct = hpPct;
	c.retreatHpPct = retreat;
	c.performLeftMs = run.performUntilMs - now;
	int32_t eta[5];
	markEtas(bot.currentPos, bot.townId, eta);
	const bool brutus = s_ev.cakeBrutusActive && s_ev.brutusId != 0;
	const auto mn = botevent::cake::markNext(e, brutus, eta);
	const uint8_t goalSite = mn.goal == botevent::MarkGoal::MACHINE ? static_cast<uint8_t>(mn.city) : MARK_SITE_ISLE;
	c.markGoal = mn.goal;
	c.markArmed = e.armed;
	c.markAtGoal = run.site == goalSite;
	c.markHelpWanted = brutus && !e.started && !run.markHelpTried;
	c.markTalking = run.talkStep != 0;
	const auto d = botevent::decide(botevent::cakeMark(), c);
	if (run.lastAct != botevent::actName(d.act)) {
		run.lastAct = botevent::actName(d.act);
		castLog(bot, fmt::format("EVENT: {} ({})", run.lastAct, d.why));
		if (d.act != Act::WAIT) {
			botlog::debug("[EVENT] act bot='{}' guid={} ev=cake act={} why={} goal={} city={} visited={} armed={} site='{}' at=({},{},{})", bot.name, bot.guid,
			                run.lastAct, d.why, botevent::markGoalName(mn.goal), mn.city >= 0 ? kMarkCity[mn.city] : "-",
			                botevent::cake::markVisitedCount(e.visited), e.armed ? 1 : 0, markSiteName(run.site), bot.currentPos.x, bot.currentPos.y,
			                bot.currentPos.z);
		}
	}

	auto markFail = [&](const char* why) {
		s_ev.markFails[why]++;
		botlog::debug("[EVENT] mark fail bot='{}' guid={} goal={} site='{}' reason={} tries={} tile=({},{},{}) at=({},{},{}) visited={} armed={}", bot.name,
		                bot.guid, botevent::markGoalName(mn.goal), markSiteName(run.site), why, run.markStepTries, run.markTile.x, run.markTile.y,
		                run.markTile.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, botevent::cake::markVisitedCount(e.visited), e.armed ? 1 : 0);
		castLog(bot, fmt::format("EVENT: errand step failed ({})", why));
		run.phase = Phase::LEAVE;
		run.lastAct = std::string("mark_") + why;
		run.leaveTries = {};
		run.talkStep = 0;
	};

	switch (d.act) {
		case Act::LEAVE:
		case Act::RETREAT:
			// A run that ends in a city ends in place: not on the machine, which the next errand bot
			// needs (scale run 1: 37 tile_busy fails, the tile held by a bot whose run had ended there).
			if (run.site < MARK_SITE_ISLE && run.markStepOff < 3) {
				const auto &mt = s_cakeLure.city[run.site].machine;
				if (std::find(mt.begin(), mt.end(), bot.currentPos) != mt.end()) {
					for (int32_t dy = -1; dy <= 1; ++dy) {
						for (int32_t dx = -1; dx <= 1; ++dx) {
							const Position p(static_cast<uint16_t>(bot.currentPos.x + dx), static_cast<uint16_t>(bot.currentPos.y + dy), bot.currentPos.z);
							if ((dx || dy) && std::find(mt.begin(), mt.end(), p) == mt.end() && standable(p, player->getID())) {
								run.markStepOff++;
								goTo(bot, p, 0);
								run.nextActMs = now + 900;
								botlog::debug("[EVENT] mark stepoff bot='{}' guid={} from=({},{},{}) to=({},{},{}) why={}", bot.name, bot.guid, bot.currentPos.x,
								                bot.currentPos.y, bot.currentPos.z, p.x, p.y, p.z, d.why);
								return true;
							}
						}
					}
				}
			}
			run.phase = Phase::LEAVE;
			run.lastAct = d.why;
			run.leaveTries = {};
			run.virtArriveMs = 0;
			run.talkStep = 0;
			botlog::debug("[EVENT] leave bot='{}' guid={} ev=cake stage=3 reason={} sec={} steps={} visited={} armed={} item={} cupcake={} hp={}%", bot.name,
			                bot.guid, d.why, (now - run.joinedMs) / 1000, run.markSteps, botevent::cake::markVisitedCount(e.visited), e.armed ? 1 : 0,
			                e.item ? 1 : 0, e.cupcake ? 1 : 0, hpPct);
			return true;
		case Act::MARK_GO: {
			const uint8_t from = run.site;
			run.site = goalSite;
			run.phase = Phase::APPROACH;
			run.tries = {};
			run.leaveTries = {};
			run.leg = Leg::STUCK;
			run.lastAct.clear();
			run.markStepTries = 0;
			run.markTile = {};
			run.markBusyMs = 0;
			s_ev.markGos++;
			botlog::debug("[EVENT] mark go bot='{}' guid={} from='{}' to='{}' goal={} visited={}({}) armed={} at=({},{},{}) leftSec={}", bot.name, bot.guid,
			                markSiteName(from), markSiteName(goalSite), botevent::markGoalName(mn.goal), botevent::cake::markVisitedCount(e.visited),
			                markVisitedStr(e.visited), e.armed ? 1 : 0, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, c.performLeftMs / 1000);
			castLog(bot, fmt::format("EVENT: errand -> {}", markSiteName(goalSite)));
			return true;
		}
		case Act::MARK_STEP: {
			// The core's step-in needs a step ONTO the tile: a bot already on one takes another.
			std::vector<Position> cands;
			if (mn.goal == botevent::MarkGoal::ISLE) {
				cands = s_ev.cakeBase;
			} else if (mn.city >= 0) {
				lureCheckMachine(static_cast<size_t>(mn.city));
				cands = s_cakeLure.city[static_cast<size_t>(mn.city)].machine;
			}
			if (run.markTile.x != 0 && bot.currentPos == run.markTile) {
				run.markDirty = true; // read the errand at once: the core's step-in has run
				run.markTile = {};
				if (++run.markStepTries > MARK_STEP_TRIES) {
					markFail("step_not_counted");
					return true;
				}
				run.nextActMs = now + 700;
				return true;
			}
			if (run.markTile.x != 0 && now - run.markStepMs > MARK_STEP_WALK_MS) {
				botlog::debug("[EVENT] mark retry bot='{}' guid={} why=unreachable tile=({},{},{}) at=({},{},{}) tries={}", bot.name, bot.guid, run.markTile.x,
				                run.markTile.y, run.markTile.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, run.markStepTries + 1);
				run.markTile = {};
				if (++run.markStepTries > MARK_STEP_TRIES) {
					markFail("unreachable");
					return true;
				}
			}
			if (run.markTile.x == 0 || !standable(run.markTile, player->getID())) {
				Position best {};
				int32_t bestD = INT32_MAX;
				for (const auto &p : cands) {
					if (p.z != bot.currentPos.z || p == bot.currentPos || !standable(p, player->getID())) {
						continue;
					}
					const int32_t dd = evCheb(p, bot.currentPos);
					if (dd < bestD) {
						bestD = dd;
						best = p;
					}
				}
				if (best.x == 0) {
					if (cands.empty()) {
						markFail("no_tile");
						return true;
					}
					// Every goal tile taken (another errand bot on the machine): wait a little. (Scale run 2:
					// this timer once reused the last step's time and failed bots that had not waited at all.)
					if (run.markBusyMs == 0) {
						run.markBusyMs = now;
					}
					run.markTile = {};
					if (now - run.markBusyMs > MARK_TILE_BUSY_MS) {
						std::string who;
						for (const auto &p : cands) {
							const auto t = g_game().map.getTile(p);
							const auto cr = t ? t->getTopCreature() : nullptr;
							who += fmt::format("{}({},{})={}{};", who.empty() ? "" : " ", p.x, p.y, cr ? cr->getName() : "-",
							                   cr && cr->getPlayer() ? (isEventRunning(cr->getPlayer()->getGUID()) ? "[event]" : "[noevent]") : "");
						}
						botlog::debug("[EVENT] mark busy bot='{}' guid={} holders={}", bot.name, bot.guid, who);
						markFail("tile_busy");
					}
					return true;
				}
				run.markTile = best;
				run.markStepMs = now;
				run.markBusyMs = 0;
			}
			if (player->listWalkDir.empty()) {
				goTo(bot, run.markTile, 0);
			}
			return true;
		}
		case Act::MARK_TALK: {
			if (s_ev.brutusId == 0) {
				run.talkStep = 0; // Brutus gone: decide again
				return true;
			}
			const Position bp = s_ev.brutusPos;
			if (run.talkStep == 0) {
				if (bp.z != bot.currentPos.z || evCheb(bp, bot.currentPos) > 2) {
					if (player->listWalkDir.empty()) {
						goTo(bot, bp, 1);
					}
					return true;
				}
				// Brutus' own keywords (npc/brutus_the_baker.lua): "help" gives the errand; "reward"
				// and "one" explain, a furniture word hands one over, "cupcake" then a flavour the other.
				run.markLines.clear();
				run.markTalkReward = mn.goal == botevent::MarkGoal::BRUTUS;
				if (!run.markTalkReward) {
					run.markHelpTried = true;
					run.markLines = { "help", "bye" };
				} else {
					static const char* kItems[3] = { "cabinet", "backpack", "tapestry" };
					static const char* kFlavours[3] = { "blueberry", "strawberry", "lemon" };
					run.markLines.emplace_back("reward");
					if (!e.item) {
						run.markLines.emplace_back(kItems[uniform_random(0, 2)]);
					}
					if (!e.cupcake) {
						run.markLines.emplace_back("cupcake");
						run.markLines.emplace_back(kFlavours[uniform_random(0, 2)]);
					}
					run.markLines.emplace_back("bye");
				}
				run.markVisitedPrev = e.visited;
				run.heldBeforeTalk = (e.item ? 1 : 0) | (e.cupcake ? 2 : 0);
				botSayLocal(player, "hi");
				run.talkStep = 1;
				run.nextActMs = now + uniform_random(1800, 2600);
				std::string said;
				for (const auto &l : run.markLines) {
					said += said.empty() ? l : "," + l;
				}
				botlog::debug("[EVENT] mark talk bot='{}' guid={} kind={} lines=hi,{} brutusDist={}", bot.name, bot.guid, run.markTalkReward ? "reward" : "help",
				                said, evCheb(bp, bot.currentPos));
				return true;
			}
			if (static_cast<size_t>(run.talkStep) <= run.markLines.size()) {
				botSayToNpc(player, run.markLines[run.talkStep - 1]);
				run.talkStep++;
				run.nextActMs = now + uniform_random(1800, 2800);
				return true;
			}
			// The dialog is over: what did the core record?
			run.talkStep = 0;
			run.markDirty = true;
			const auto after = errandRead(bot.guid, player, 0);
			if (!run.markTalkReward) {
				s_ev.markHelps++;
				botlog::debug("[EVENT] mark help bot='{}' guid={} started={}", bot.name, bot.guid, after.started ? 1 : 0);
				return true;
			}
			const bool gotItem = after.item && !(run.heldBeforeTalk & 1);
			const bool gotCup = after.cupcake && !(run.heldBeforeTalk & 2);
			s_ev.markItems += gotItem ? 1 : 0;
			s_ev.markCupcakes += gotCup ? 1 : 0;
			std::string said;
			for (const auto &l : run.markLines) {
				said += said.empty() ? l : "," + l;
			}
			botlog::debug("[EVENT] mark reward bot='{}' guid={} said={} gotItem={} gotCupcake={} item={} cupcake={}", bot.name, bot.guid, said, gotItem ? 1 : 0,
			                gotCup ? 1 : 0, after.item ? 1 : 0, after.cupcake ? 1 : 0);
			if (after.item && after.cupcake) {
				s_ev.markDone++;
				botlog::debug("[EVENT] mark done bot='{}' guid={} visited=5 runSec={} runSteps={}", bot.name, bot.guid, (now - run.joinedMs) / 1000, run.markSteps);
				castLog(bot, "EVENT: Brutus' errand done, reward taken");
			} else if (++run.markTalkTries >= 2) {
				markFail("reward_refused");
			}
			return true;
		}
		default:
			return true;
	}
}

// =============================================================================================
// The Lightbearer (#52): torch from Lucius, then one basin after another
// =============================================================================================

bool BotEngine::eventLbPerform(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player) {
	const int64_t now = OTSYS_TIME();
	const int64_t maxHp = player->getMaxHealth();
	const int32_t hpPct = maxHp > 0 ? static_cast<int32_t>(static_cast<int64_t>(player->getHealth()) * 100 / maxHp) : 100;
	const int32_t retreat = static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_RETREAT_HP_PCT));
	if (now < run.nextActMs && hpPct >= retreat) {
		return true;
	}
	run.nextActMs = now + 500;
	const int64_t nowTs = static_cast<int64_t>(std::time(nullptr));

	// The bot's state as the core has it: at once after its own torch use or talk, else every 5 s.
	const auto &p = lbPlayerRead(bot.guid, player, run.lbDirty ? 0 : 5000);
	run.lbDirty = false;
	// A lighting / a torch is counted when the core's state moves (never on the bot's own say-so).
	if (run.lbKnown) {
		const int32_t tripSec = static_cast<int32_t>((now - run.lbLegMs) / 1000);
		const uint16_t gained = static_cast<uint16_t>(p.s.litMask & ~run.lbMaskPrev);
		for (int32_t i = 0; i < LB_BASINS; ++i) {
			if (!((gained >> i) & 1)) {
				continue;
			}
			s_ev.lbLights++;
			s_ev.lbByBasin[static_cast<size_t>(i)]++;
			s_ev.lbTripSec.push_back(tripSec);
			run.lbLit++;
			botlog::debug("[EVENT] lb lit bot='{}' guid={} basin={} at=({},{},{}) tripSec={} uses={} lit={}/10 ({}) worldMinLeft={}", bot.name, bot.guid, i + 1,
			                bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, tripSec, run.lbTries, botevent::lightbearer::bits(p.s.litMask),
			                lbMaskStr(p.s.litMask), lbMinutesLeft(i, nowTs));
			castLog(bot, fmt::format("EVENT: basin {} lit ({}/10)", i + 1, botevent::lightbearer::bits(p.s.litMask)));
			run.lbTries = 0;
			run.lbReachTries = 0;
			run.lbTile = {};
			run.lbLegMs = now;
		}
		if (p.s.hasTorch && !run.lbTorchPrev) {
			s_ev.lbTorches++;
			s_ev.lbTripSec.push_back(tripSec);
			botlog::debug("[EVENT] lb torch bot='{}' guid={} given={} tripSec={} talks={}", bot.name, bot.guid, p.s.torchGiven ? 1 : 0, tripSec, run.lbTalkTries);
			castLog(bot, "EVENT: got a magical torch from Lucius");
			run.lbLegMs = now;
		}
	}
	run.lbKnown = true;
	run.lbMaskPrev = p.s.litMask;
	run.lbTorchPrev = p.s.hasTorch;

	const int32_t level = static_cast<int32_t>(player->getLevel());
	const auto n = lbNext(p.s, bot.currentPos, bot.townId, level, run.lbSkip);
	const uint8_t goalSite = lbSiteFor(n);
	botevent::Ctx c;
	c.active = eventActive(run.ev);
	c.stage = 1;
	c.hpPct = hpPct;
	c.retreatHpPct = retreat;
	c.performLeftMs = run.performUntilMs - now;
	c.lbGoal = n.goal;
	c.lbAtGoal = n.goal != botevent::LbGoal::DONE && run.site == goalSite;
	c.lbTalking = run.talkStep != 0;
	const auto d = botevent::decide(botevent::lightbearerBasins(), c);
	if (run.lastAct != botevent::actName(d.act)) {
		run.lastAct = botevent::actName(d.act);
		castLog(bot, fmt::format("EVENT: {} ({})", run.lastAct, d.why));
		if (d.act != Act::WAIT) {
			botlog::debug("[EVENT] act bot='{}' guid={} ev=lightbearer act={} why={} goal={} basin={} torch={} lit={} skip={} site='{}' at=({},{},{})", bot.name,
			                bot.guid, run.lastAct, d.why, botevent::lbGoalName(n.goal), n.basin + 1, p.s.hasTorch ? 1 : 0, lbMaskStr(p.s.litMask),
			                lbMaskStr(run.lbSkip), kLbSite[run.site].site.name, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		}
	}

	// A failed basin is given up for this run (the next one is decided again); a failed Lucius ends the run.
	auto lbFail = [&](const char* why) {
		s_ev.lbFails[why]++;
		const int8_t core = kLbSite[run.site].core;
		botlog::debug("[EVENT] lb fail bot='{}' guid={} site='{}' basin={} reason={} uses={} reachTries={} tile=({},{},{}) at=({},{},{}) lit={} torch={}", bot.name,
		                bot.guid, kLbSite[run.site].site.name, core + 1, why, run.lbTries, run.lbReachTries, run.lbTile.x, run.lbTile.y, run.lbTile.z,
		                bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, lbMaskStr(p.s.litMask), p.s.hasTorch ? 1 : 0);
		castLog(bot, fmt::format("EVENT: {} failed ({})", kLbSite[run.site].site.name, why));
		run.lbTile = {};
		run.lbTries = 0;
		run.lbReachTries = 0;
		run.lbBusyMs = 0;
		run.talkStep = 0;
		run.lastAct.clear();
		if (core >= 0) {
			run.lbSkip = static_cast<uint16_t>(run.lbSkip | (1u << core));
			return;
		}
		run.phase = Phase::LEAVE;
		run.lastAct = std::string("lb_") + why;
		run.leaveTries = {};
	};

	switch (d.act) {
		case Act::LEAVE:
		case Act::RETREAT:
			run.phase = Phase::LEAVE;
			run.lastAct = d.why;
			run.leaveTries = {};
			run.virtArriveMs = 0;
			run.talkStep = 0;
			botlog::debug("[EVENT] leave bot='{}' guid={} ev=lightbearer reason={} sec={} litRun={} lit={}/10 ({}) skip={} torch={} hp={}%", bot.name, bot.guid,
			                d.why, (now - run.joinedMs) / 1000, run.lbLit, botevent::lightbearer::bits(p.s.litMask), lbMaskStr(p.s.litMask),
			                lbMaskStr(run.lbSkip), p.s.hasTorch ? 1 : 0, hpPct);
			return true;
		case Act::LB_GO: {
			const uint8_t from = run.site;
			run.site = goalSite;
			run.phase = Phase::APPROACH;
			run.tries = {};
			run.leaveTries = {};
			run.leg = Leg::STUCK;
			run.lastAct.clear();
			run.lbTile = {};
			run.lbTries = 0;
			run.lbReachTries = 0;
			run.lbBusyMs = 0;
			run.lbLegMs = now;
			s_ev.lbGos++;
			botlog::debug("[EVENT] lb go bot='{}' guid={} from='{}' to='{}' goal={} basin={} basinMinLeft={} torch={} lit={} at=({},{},{}) leftSec={}", bot.name,
			                bot.guid, kLbSite[from].site.name, kLbSite[goalSite].site.name, botevent::lbGoalName(n.goal), n.basin + 1,
			                n.basin >= 0 ? lbMinutesLeft(n.basin, nowTs) : -1, p.s.hasTorch ? 1 : 0, lbMaskStr(p.s.litMask), bot.currentPos.x,
			                bot.currentPos.y, bot.currentPos.z, c.performLeftMs / 1000);
			castLog(bot, fmt::format("EVENT: lightbearer -> {}", kLbSite[goalSite].site.name));
			return true;
		}
		case Act::LB_TALK: {
			// Lucius walks about his spot: find him near it.
			std::shared_ptr<Npc> lucius;
			for (const auto &cr : Spectators().find<Npc>(toPos(kLbSite[0].site.stand), false, 8, 8, 8, 8)) {
				if (cr && !cr->isRemoved() && lower(cr->getName()) == "lucius") {
					lucius = cr->getNpc();
					break;
				}
			}
			if (!lucius) {
				run.talkStep = 0;
				if (run.lbTalkMs == 0) {
					run.lbTalkMs = now;
				} else if (now - run.lbTalkMs > 20000) {
					lbFail("npc_absent");
				}
				return true;
			}
			const Position lp = lucius->getPosition();
			if (run.talkStep == 0) {
				if (lp.z != bot.currentPos.z || evCheb(lp, bot.currentPos) > 2) {
					if (player->listWalkDir.empty()) {
						goTo(bot, lp, 1);
					}
					return true;
				}
				// Lucius' own keywords (npc/lucius.lua): "mission" asks for the torch, "yes" takes it.
				botSayLocal(player, "hi");
				run.talkStep = 1;
				run.lbTalkMs = now;
				run.nextActMs = now + uniform_random(1800, 2600);
				s_ev.lbTalks++;
				botlog::debug("[EVENT] lb talk bot='{}' guid={} lines=hi,mission,yes luciusDist={} torchGiven={}", bot.name, bot.guid, evCheb(lp, bot.currentPos),
				                p.s.torchGiven ? 1 : 0);
				return true;
			}
			static const char* kLines[2] = { "mission", "yes" };
			if (run.talkStep <= 2) {
				botSayToNpc(player, kLines[run.talkStep - 1]);
				run.talkStep++;
				run.nextActMs = now + uniform_random(1800, 2800);
				return true;
			}
			// The dialog is over: did the core hand the torch over?
			run.talkStep = 0;
			run.lbDirty = true;
			const auto &after = lbPlayerRead(bot.guid, player, 0);
			if (!after.s.hasTorch && ++run.lbTalkTries >= 2) {
				lbFail(after.s.torchGiven ? "torch_lost" : "torch_refused");
			}
			return true;
		}
		case Act::LB_LIGHT: {
			const auto &ls = kLbSite[run.site];
			const Position bp = ls.basin;
			const auto tile = g_game().map.getTile(bp);
			std::shared_ptr<Item> basin;
			if (tile) {
				if (const auto* items = tile->getItemList()) {
					for (const auto &it : *items) {
						if (it && it->getID() == kLbBasinId) {
							basin = it;
							break;
						}
					}
				}
			}
			if (!basin) {
				lbFail("no_basin");
				return true;
			}
			if (bot.currentPos.z == bp.z && evCheb(bot.currentPos, bp) <= 1) {
				if (run.lbUseMs != 0 && now - run.lbUseMs < 1500) {
					return true; // the KV is read again at once (lbDirty): the lighting shows up above
				}
				if (run.lbTries >= LB_TRIES) {
					lbFail("light_not_counted");
					return true;
				}
				const auto torch = g_game().findItemOfType(player, kLbTorchId, true, -1);
				if (!torch) {
					run.lbDirty = true; // next() sends the bot back to Lucius (or ends the errand)
					return true;
				}
				// The torch from the backpack (0xFFFF container position, as the client sends it) onto the
				// basin's own stack index: magical_torch's Action resolves the basin and does the rest.
				Position fromPos;
				uint8_t fromStack = 0;
				g_game().internalGetPosition(torch, fromPos, fromStack);
				const int32_t sp = tile->getThingIndex(basin);
				const auto dir = getDirectionTo(bot.currentPos, bp);
				if (player->getDirection() != dir) {
					botTurn(player, dir);
				}
				const bool ok = g_actions().useItemEx(player, fromPos, bp, static_cast<uint8_t>(std::clamp(sp, 0, 255)), torch, false);
				run.lbTries++;
				run.lbUseMs = now;
				run.lbDirty = true;
				run.nextActMs = now + 700;
				s_ev.lbUses++;
				botlog::debug("[EVENT] lb use bot='{}' guid={} basin={} '{}' ok={} try={} stack={} at=({},{},{}) worldMinLeft={}", bot.name, bot.guid, ls.core + 1,
				                ls.site.name, ok ? 1 : 0, run.lbTries, sp, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, lbMinutesLeft(ls.core, nowTs));
				return true;
			}
			if (run.lbTile.x != 0 && now - run.lbTileMs > LB_REACH_MS) {
				botlog::debug("[EVENT] lb retry bot='{}' guid={} why=unreachable tile=({},{},{}) at=({},{},{}) tries={}", bot.name, bot.guid, run.lbTile.x,
				                run.lbTile.y, run.lbTile.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, run.lbReachTries + 1);
				run.lbTile = {};
				if (++run.lbReachTries >= LB_TRIES) {
					lbFail("unreachable");
					return true;
				}
			}
			if (run.lbTile.x == 0 || !standable(run.lbTile, player->getID())) {
				Position best {};
				int32_t bestD = INT32_MAX;
				for (int32_t dy = -1; dy <= 1; ++dy) {
					for (int32_t dx = -1; dx <= 1; ++dx) {
						const Position q(static_cast<uint16_t>(bp.x + dx), static_cast<uint16_t>(bp.y + dy), bp.z);
						if ((!dx && !dy) || !standable(q, player->getID())) {
							continue;
						}
						const int32_t dd = q.z == bot.currentPos.z ? evCheb(q, bot.currentPos) : 1000;
						if (dd < bestD) {
							bestD = dd;
							best = q;
						}
					}
				}
				if (best.x == 0) {
					// Every tile next to the basin taken (players, bots, its own creatures): wait a little.
					if (run.lbBusyMs == 0) {
						run.lbBusyMs = now;
					} else if (now - run.lbBusyMs > LB_TILE_BUSY_MS) {
						lbFail("tile_busy");
					}
					return true;
				}
				run.lbBusyMs = 0;
				run.lbTile = best;
				run.lbTileMs = now;
			}
			if (player->listWalkDir.empty()) {
				goTo(bot, run.lbTile, 0);
			}
			return true;
		}
		default:
			return true;
	}
}

// =============================================================================================
// Christmas (#59): the Santa visit (the Grynch raid runs through eventPerform)
// =============================================================================================

bool BotEngine::eventSantaPerform(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player) {
	const int64_t now = OTSYS_TIME();
	const int64_t maxHp = player->getMaxHealth();
	const int32_t hpPct = maxHp > 0 ? static_cast<int32_t>(static_cast<int64_t>(player->getHealth()) * 100 / maxHp) : 100;
	const int32_t retreat = static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_RETREAT_HP_PCT));
	if (now < run.nextActMs && hpPct >= retreat) {
		return true;
	}
	run.nextActMs = now + 500;
	const size_t si = std::min<size_t>(run.site, SANTA_N - 1);
	const auto &sc = kSantaCity[si];

	// The claim as the core has it: at once after the bot's own "present", else every 5 s.
	const bool claimed = santaClaimRead(bot.guid, player, run.santaDirty ? 0 : 5000);
	run.santaDirty = false;
	if (run.santaKnown && claimed && !run.santaPrev) {
		const int32_t tripSec = static_cast<int32_t>((now - run.joinedMs) / 1000);
		s_xmas.presents++;
		s_xmas.presentsBy[si]++;
		s_xmas.santaTripSec.push_back(tripSec);
		botlog::debug("[EVENT] santa present bot='{}' guid={} santa='{}' tripSec={} talks={} bag={} occ={} at=({},{},{})", bot.name, bot.guid, sc.city, tripSec,
		                run.santaTalkTries, player->getItemTypeCount(6510), s_xmas.occ, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		castLog(bot, fmt::format("EVENT: Santa Claus in {} gave me a present", sc.city));
	}
	run.santaKnown = true;
	run.santaPrev = claimed;

	// Santa walks about his tile (walkRadius 2): the scan's id, else a look round his tile.
	std::shared_ptr<Npc> santa;
	if (const auto id = s_xmas.santaId[si]; id != 0) {
		if (const auto cr = g_game().getCreatureByID(id); cr && !cr->isRemoved() && cr->getNpc()) {
			santa = cr->getNpc();
		}
	}
	if (!santa) {
		for (const auto &cr : Spectators().find<Npc>(sc.pos, false, 6, 6, 6, 6)) {
			if (cr && !cr->isRemoved() && cr->getPosition().z == sc.pos.z && lower(cr->getName()) == kSantaName) {
				santa = cr->getNpc();
				break;
			}
		}
	}
	const Position sp = santa ? santa->getPosition() : sc.pos;

	botevent::Ctx c;
	c.active = eventRunActive(run);
	c.stage = 1;
	c.hpPct = hpPct;
	c.retreatHpPct = retreat;
	c.performLeftMs = run.performUntilMs - now;
	c.santaClaimed = claimed;
	c.santaNear = santa && sp.z == bot.currentPos.z && evCheb(sp, bot.currentPos) <= 2;
	c.santaTalking = run.talkStep != 0;
	const auto d = botevent::decide(botevent::santaVisit(), c);
	if (run.lastAct != botevent::actName(d.act)) {
		run.lastAct = botevent::actName(d.act);
		castLog(bot, fmt::format("EVENT: {} ({})", run.lastAct, d.why));
		botlog::debug("[EVENT] act bot='{}' guid={} ev=santa act={} why={} santa='{}' found={} dist={} claimed={} at=({},{},{})", bot.name, bot.guid, run.lastAct, d.why,
		                sc.city, santa ? 1 : 0, sp.z == bot.currentPos.z ? evCheb(sp, bot.currentPos) : -1, claimed ? 1 : 0, bot.currentPos.x, bot.currentPos.y,
		                bot.currentPos.z);
	}
	auto leave = [&](const char* why) {
		run.phase = Phase::LEAVE;
		run.lastAct = why;
		run.leaveTries = {};
		run.virtArriveMs = 0;
		run.talkStep = 0;
		botlog::debug("[EVENT] leave bot='{}' guid={} ev=santa reason={} santa='{}' sec={} claimed={} talks={} hp={}%", bot.name, bot.guid, why, sc.city,
		                (now - run.joinedMs) / 1000, claimed ? 1 : 0, run.santaTalkTries, hpPct);
	};
	auto fail = [&](const char* why) {
		s_xmas.santaFails[why]++;
		botlog::debug("[EVENT] santa fail bot='{}' guid={} santa='{}' reason={} talks={} found={} at=({},{},{})", bot.name, bot.guid, sc.city, why, run.santaTalkTries,
		                santa ? 1 : 0, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		castLog(bot, fmt::format("EVENT: no present from Santa in {} ({})", sc.city, why));
		leave(why);
	};

	switch (d.act) {
		case Act::LEAVE:
		case Act::RETREAT:
			leave(d.why);
			return true;
		case Act::SEARCH: {
			if (!santa) {
				// Not on the map near his tile (the calendar opened after the boot that places him, or a GM
				// removed him): wait SANTA_ABSENT_MS at his tile, then give up.
				run.santaAbsentMs = run.santaAbsentMs ? run.santaAbsentMs : now;
				if (now - run.santaAbsentMs > SANTA_ABSENT_MS) {
					fail("npc_absent");
				}
				return true;
			}
			run.santaAbsentMs = 0;
			if (sp.z == bot.currentPos.z && evCheb(sp, bot.currentPos) <= 10) {
				if (player->listWalkDir.empty()) {
					goTo(bot, sp, 1);
				}
			} else if (now >= run.nextWalkMs) {
				run.nextWalkMs = now + 8000;
				eventWalkTo(bot, run, sp);
			}
			return true;
		}
		case Act::SANTA_TALK: {
			// Santa's own keywords (npc/santa_claus.lua; official transcript): "hi", "present", then "bye".
			if (run.talkStep == 0) {
				if (!santa) {
					return true;
				}
				botSayLocal(player, "hi");
				run.talkStep = 1;
				run.santaTalkTries++;
				s_xmas.santaTalks++;
				run.nextActMs = now + uniform_random(1800, 2600);
				botlog::debug("[EVENT] santa talk bot='{}' guid={} santa='{}' lines=hi,present,bye dist={} try={}", bot.name, bot.guid, sc.city, evCheb(sp, bot.currentPos),
				                run.santaTalkTries);
				return true;
			}
			if (run.talkStep == 1) {
				botSayToNpc(player, "present");
				run.talkStep = 2;
				run.santaDirty = true;
				run.nextActMs = now + uniform_random(1800, 2800);
				return true;
			}
			if (run.talkStep == 2) {
				botSayToNpc(player, "bye");
				run.talkStep = 3;
				run.santaDirty = true;
				run.nextActMs = now + uniform_random(1200, 2000);
				return true;
			}
			// The dialog is over: did the core record the present? (read at once above: santaDirty)
			run.talkStep = 0;
			if (!santaClaimRead(bot.guid, player, 0) && run.santaTalkTries >= 2) {
				fail("present_refused");
			}
			return true;
		}
		default:
			return true;
	}
}

// =============================================================================================
// Orcsoberfest (#85) + Rise of Devovorga (#68)
// =============================================================================================

// World adapter, every 10 s: the scheduler's windows (botcompat::eventView), the tent teleport, the cauldron (a scan of
// the 17 spots), the island census, the core's Devovorga world state (KV `devovorga`/`world`; the window from events.xml), and the tiles
// bot pathfinding routes around while the island is open.
void BotEngine::eventOdWorldTick(int64_t nowMs) {
	if (nowMs < s_od.nextMs) {
		return;
	}
	s_od.nextMs = nowMs + 10000;
	// --- Orcsoberfest
	const bool orWas = s_od.orKvActive, tentWas = s_od.tent;
	const int32_t cauldronWas = s_od.cauldron;
	const Position cauldronPosWas = s_od.cauldronPos;
	const auto orView = botcompat::eventView("orcsoberfest");
	s_od.orKvFound = orView.found;
	s_od.orKvActive = orView.active;
	s_od.tent = tileHasItemId(kOrTent, kOrTentItem);
	if (s_od.tent) {
		// The cauldron: the last place first, else the 17 spots' free-tile rings (freeSpot: radius 4).
		int32_t found = -1;
		Position at {};
		if (s_od.cauldron >= 0 && tileHasItemId(s_od.cauldronPos, kOrCauldron)) {
			found = s_od.cauldron;
			at = s_od.cauldronPos;
		}
		for (int32_t i = 0; found < 0 && i < OR_TOWNS; ++i) {
			const auto &sp = kOrTowns[i].spot;
			for (int32_t dx = -4; dx <= 4 && found < 0; ++dx) {
				for (int32_t dy = -4; dy <= 4 && found < 0; ++dy) {
					const Position p(static_cast<uint16_t>(sp.x + dx), static_cast<uint16_t>(sp.y + dy), sp.z);
					if (tileHasItemId(p, kOrCauldron)) {
						found = i;
						at = p;
					}
				}
			}
		}
		if (found != s_od.cauldron || at != s_od.cauldronPos) {
			s_od.cauldronSinceMs = found >= 0 ? nowMs : 0;
		}
		s_od.cauldron = found;
		s_od.cauldronPos = at;
		if (found >= 0) {
			auto &site = s_orSchnSite[static_cast<size_t>(found)];
			const auto town = g_game().map.towns.getTown(std::string(kOrTowns[found].townName));
			site.name = kOrTowns[found].name;
			site.townId = town ? town->getID() : 0;
			site.region = kOrLair;
			site.stand = toPt(kOrLairArrive);
			site.arriveRadius = 3;
			site.legScriptId = kOrTowns[found].leg; // #85 routes: Farmine / Venore, then a walk to the cauldron
			site.legThenWalk = site.legScriptId != 0;
			site.backScriptId = 0;
			site.gate = toPt(at);
			site.gateFront = { at.x, at.y + 1, at.z }; // the exit teleport's landing: outsidePos(), south of it
			site.home = site.gateFront;
		}
		if (s_od.islandScanMs == 0 || nowMs - s_od.islandScanMs > 600000) {
			odScanIslandGames(nowMs); // the minigames' casks, beams and rods (the overlay loads at boot)
		}
		s_od.islandLive = 0;
		s_od.orgersLive = 0;
		s_od.orgersZ11 = 0;
		s_od.orgersZ12 = 0;
		s_od.orgerPos.clear();
		const Position c(33830, 31062, 7);
		for (const auto &m : Spectators().find<Monster>(c, false, 91, 91, 83, 83)) {
			if (m && !m->isRemoved() && m->getHealth() > 0 && !m->getMaster() && kOrIsland.contains(toPt(m->getPosition()))
			    && botevent::orcs::isIslandPrey(lower(m->getName()))) {
				s_od.islandLive++;
			}
		}
		const Position cc(33831, 31070, 11);
		for (const auto &m : Spectators().find<Monster>(cc, true, 74, 74, 66, 66)) {
			if (m && !m->isRemoved() && m->getHealth() > 0 && kOrCave.contains(toPt(m->getPosition())) && botevent::orcs::isOrger(lower(m->getName()))) {
				s_od.orgersLive++;
				(m->getPosition().z == 11 ? s_od.orgersZ11 : s_od.orgersZ12)++;
				s_od.orgerPos.push_back(m->getPosition());
			}
		}
	} else {
		s_od.cauldron = -1;
		s_od.cauldronPos = {};
		s_od.cauldronSinceMs = 0;
		s_od.islandScanMs = 0;
	}
	if (tentWas != s_od.tent || cauldronWas != s_od.cauldron || cauldronPosWas != s_od.cauldronPos) {
		// The tent, the island's game teleports, the cave's and the lair's, and the cauldron: walk-on teleports
		// for anyone; a bot walking past routes round them (its own STEP onto one moves with FLAG_NOLIMIT).
		s_odAvoid.clear();
		if (s_od.tent) {
			s_odAvoid.push_back(kOrTent);
			for (const auto &p : kOrAvoid) {
				s_odAvoid.push_back(p);
			}
		}
		if (s_od.cauldron >= 0) {
			s_odAvoid.push_back(s_od.cauldronPos);
		}
		applyBotAvoidTiles();
	}
	if (orWas != s_od.orKvActive || tentWas != s_od.tent || cauldronWas != s_od.cauldron || cauldronPosWas != s_od.cauldronPos) {
		botlog::debug("[EVENT] orcsoberfest world kv={} active={} tent={} cauldron={} '{}' at=({},{},{}) islandLive={} orgersLive={} avoid={}", s_od.orKvFound ? 1 : 0,
		                s_od.orKvActive ? 1 : 0, s_od.tent ? 1 : 0, s_od.cauldron, s_od.cauldron >= 0 ? kOrTowns[s_od.cauldron].name : "-", s_od.cauldronPos.x,
		                s_od.cauldronPos.y, s_od.cauldronPos.z, s_od.islandLive, s_od.orgersLive, s_odAvoid.size());
	}
	// --- Rise of Devovorga
	const bool dvWas = s_od.dvKvActive, openWas = odPortalsOpen(), rewardWas = odRewardOpen();
	const int32_t stageWas = s_od.dvStage;
	const auto dv = botcompat::eventView("devovorga");
	s_od.dvKvFound = dv.found;
	s_od.dvKvActive = dv.active;
	const auto w = g_kv().scoped("devovorga")->get("world");
	s_od.dvWorld = w && std::holds_alternative<MapType>(w->getVariant());
	if (s_od.dvWorld) {
		const auto &m = std::get<MapType>(w->getVariant());
		const auto num = [&m](const std::string &k) -> int64_t {
			const auto it = m.find(k);
			return it != m.end() && it->second ? std::llround(it->second->getNumber()) : 0;
		};
		const auto flag = [&m](const std::string &k) -> bool {
			const auto it = m.find(k);
			if (it == m.end() || !it->second) {
				return false;
			}
			return std::holds_alternative<BooleanType>(it->second->getVariant()) ? it->second->get<BooleanType>() : it->second->getNumber() != 0.0;
		};
		s_od.dvOcc = num("occ");
		s_od.dvStage = static_cast<int32_t>(num("stage"));
		s_od.dvResult = static_cast<int32_t>(num("result"));
		s_od.dvRewardUntil = num("rewardUntil");
		s_od.dvRumbled = flag("rumbled");
		s_od.dvS2done = flag("s2done");
		const int32_t wakesWas = s_od.dvWakes;
		s_od.dvWakes = static_cast<int32_t>(num("wakes"));
		if (s_od.dvWakes != wakesWas) {
			botlog::debug("[EVENT] devovorga wakes {} -> {} stage={}", wakesWas, s_od.dvWakes, num("stage"));
		}
		const auto it = m.find("sub");
		s_od.dvSub = it != m.end() && it->second ? it->second->get<StringType>() : std::string();
	} else {
		s_od.dvOcc = 0;
		s_od.dvStage = 0;
		s_od.dvResult = -1;
	}
	if (odPortalsOpen() || s_ev.forcedUntil[evIdx(EventId::DEVO_INCARNATION)] > nowMs) {
		for (int32_t i = 0; i < 5; ++i) {
			bool alive = false;
			for (const auto &mo : Spectators().find<Monster>(kDevoInc[i].spawn, false, 14, 14, 18, 18)) {
				alive = alive || (mo && !mo->isRemoved() && mo->getHealth() > 0 && lower(mo->getName()) == botevent::devo::INC[i].boss);
			}
			s_od.incAlive[static_cast<size_t>(i)] = alive;
		}
	}
	if (dvWas != s_od.dvKvActive || openWas != odPortalsOpen() || rewardWas != odRewardOpen() || stageWas != s_od.dvStage) {
		botlog::debug("[EVENT] devovorga world kv={} active={} world={} occ={} stage={} rumbled={} s2done={} sub='{}' result={} rewardLeft={}s portals={} reward={}",
		                s_od.dvKvFound ? 1 : 0, s_od.dvKvActive ? 1 : 0, s_od.dvWorld ? 1 : 0, s_od.dvOcc, s_od.dvStage, s_od.dvRumbled ? 1 : 0,
		                s_od.dvS2done ? 1 : 0, s_od.dvSub, s_od.dvResult, std::max<int64_t>(0, s_od.dvRewardUntil - static_cast<int64_t>(std::time(nullptr))),
		                odPortalsOpen() ? 1 : 0, odRewardOpen() ? 1 : 0);
	}
}

// The join's extra gates (tryJoinEvent). False = the bot does not go (asleep / the place unknown); `in` gets
// limitReached when the bot has nothing left to do there (the core would refuse it).
bool BotEngine::eventOdJoinGate(BotState &bot, EventId ev, const std::shared_ptr<Player> &player, botevent::JoinIn &in, int32_t forceRoll) {
	const int64_t now = OTSYS_TIME();
	if (isOdAwakeOnly(ev) && (bot.hibernated || !player)) {
		s_od.joinAsleep++;
		return false;
	}
	if (ev == EventId::ORCS_SCHNITZEL && forceRoll <= 0 && s_ev.forcedUntil[evIdx(ev)] <= now
	    && (s_od.cauldronSinceMs == 0 || now - s_od.cauldronSinceMs < OR_CAULDRON_KNOWN_MS)) {
		s_od.joinUnknown++; // nobody has told the bot where the cauldron is yet
		return false;
	}
	if (in.roll > in.chancePct) {
		return true; // the KV is read only when the roll lets the bot go
	}
	if (ev == EventId::ORCS_SCHNITZEL && s_od.cauldron >= 0 && !kOrTowns[s_od.cauldron].walk) {
		s_od.joinNoRoute++;
		in.limitReached = true;
	} else if (ev == EventId::ORCS_SCHNITZEL && s_od.cauldron >= 0 && in.level < kOrTowns[s_od.cauldron].minLevel) {
		s_od.joinTownLevel++; // #85 routes: Farmine's leg levitates (level 12)
		in.limitReached = true;
	} else if (ev == EventId::ORCS_SCHNITZEL && odPoints(player) >= botevent::orcs::MAX_POINTS) {
		in.limitReached = true;
	} else if (ev == EventId::ORCS_FEEDING && !botevent::orcs::feedingAffordable(odPoints(player), odFeedAccessLeft(player))) {
		s_od.joinPoor++;
		in.limitReached = true;
	} else if (ev == EventId::DEVO_INCARNATION) {
		bool any = false;
		for (int32_t i = 0; i < 5; ++i) {
			any = any || (kDevoInc[i].reachable && botevent::devo::fits(i, in.level));
		}
		if (!any) {
			s_od.joinNoPortal++;
			in.limitReached = true;
		}
	} else if (ev == EventId::DEVO_REWARD) {
		if (!odDevoEligible(player)) {
			s_od.joinNotEligible++;
			in.limitReached = true;
		} else if (odChestsDone(player)) { // #68 routes: every chest of its level, not only the statue
			s_od.joinClaimed++;
			in.limitReached = true;
		}
	} else if (ev == EventId::ORCS_GAMES) {
		// Every point game on this bot's own cooldown (the core's player KV): fishing alone is no run.
		using G = botevent::orcsgames::Game;
		if (odGameCooldown(player, G::HAMMER) > 0 && odGameCooldown(player, G::WHACK) > 0 && odGameCooldown(player, G::SAUSAGE) > 0
		    && odGameCooldown(player, G::RACE) > 0) {
			s_od.joinGamesCool++;
			in.limitReached = true;
		}
	} else if (ev == EventId::ORCS_FEAST) {
		// The way in is the Feeding Grounds (10 Schnitzel Points or access time left); King Chuck sees a character
		// once an hour and 3 times in 20 hours; a real player in the lever room or the arena has the feast (owner rule).
		std::string who;
		if (!botevent::orcs::feedingAffordable(odPoints(player), odFeedAccessLeft(player))) {
			s_od.joinPoor++;
			in.limitReached = true;
		} else if (odFeastCooldown(player) > 0) {
			s_od.joinFeastCool++;
			in.limitReached = true;
		} else if (odRealIn(kFtLobbyBox, &who) + odRealIn(kFtArena, &who) > 0) {
			s_od.joinFeastReal++;
			in.limitReached = true;
			botlog::debug("[EVENT] lane skip bot='{}' guid={} ev=orcs_feast real='{}' where=lobby_or_arena", bot.name, bot.guid, who);
		}
	}
	return true;
}

// The run's site (startEventRun). False = no site this bot can use.
bool BotEngine::eventOdStart(BotState &bot, EventRun &run, bool force) {
	const auto player = bot.getPlayer();
	const int32_t level = player ? static_cast<int32_t>(player->getLevel()) : static_cast<int32_t>(bot.cachedLevel);
	if (run.ev == EventId::ORCS_SCHNITZEL) {
		if (s_od.cauldron < 0) {
			return false;
		}
		run.site = static_cast<uint8_t>(s_od.cauldron);
		s_od.schnJoin[run.site]++;
		run.odPoints = odPoints(player);
		botlog::debug("[EVENT] schnitzel start bot='{}' guid={} town='{}' cauldron=({},{},{}) points={} knownSec={} leg={} lvl={}", bot.name, bot.guid,
		                kOrTowns[run.site].name, s_od.cauldronPos.x, s_od.cauldronPos.y, s_od.cauldronPos.z, run.odPoints, (OTSYS_TIME() - s_od.cauldronSinceMs) / 1000,
		                kOrTowns[run.site].leg, level);
		return true;
	}
	if (run.ev == EventId::DEVO_INCARNATION) {
		botevent::devo::PortalIn in[5];
		for (int32_t i = 0; i < 5; ++i) {
			const auto &s = kDevoInc[i].site;
			in[i].reachable = kDevoInc[i].reachable;
			in[i].alive = s_od.incAlive[static_cast<size_t>(i)];
			const bool here = bot.townId == s.townId;
			const int32_t tiles = evCheb(bot.currentPos, toPos(s.gate));
			in[i].etaSec = static_cast<int32_t>(botevent::virtualEtaMs(here ? tiles : std::min(tiles, 300), here ? (s.legScriptId ? 1 : 0) : 1) / 1000);
		}
		for (const auto &[g, r] : eventRuns_) {
			if (g != bot.guid && r.ev == EventId::DEVO_INCARNATION) {
				in[std::min<size_t>(r.site, 4)].crowd++;
			}
		}
		int32_t pick = botevent::devo::pickPortal(in, level);
		if (pick < 0 && force) {
			pick = 1;
		}
		if (pick < 0) {
			s_od.joinLairsFull++; // every lair that fits the level holds LAIR_CAP bots already
			return false;
		}
		run.site = static_cast<uint8_t>(pick);
		s_od.incJoin[run.site]++;
		botlog::debug("[EVENT] devo start bot='{}' guid={} lvl={} portal={} lair='{}' alive={} eta={}s crowd={}", bot.name, bot.guid, level,
		                botevent::devo::INC[pick].key, kDevoInc[pick].site.name, in[pick].alive ? 1 : 0, in[pick].etaSec, in[pick].crowd);
		return true;
	}
	if (run.ev == EventId::DEVO_REWARD) {
		// The nearest walkable portal (any portal leads an eligible character into the room).
		int32_t best = 0, bestD = INT32_MAX;
		for (int32_t i = 0; i < 3; ++i) {
			const auto &s = kDevoRewardSite[static_cast<size_t>(i)];
			const int32_t d = (bot.townId == s.townId ? 0 : 1000) + evCheb(bot.currentPos, toPos(s.gate));
			if (d < bestD) {
				bestD = d;
				best = i;
			}
		}
		run.site = static_cast<uint8_t>(best);
		run.odEligible = odDevoEligible(player);
		run.odClaimed = odStatueClaimed(player);
		run.odChestMask = player ? odChestMask(player) : 0;
		botlog::debug("[EVENT] devo reward start bot='{}' guid={} lvl={} via='{}' eligible={} claimed={} chestMask={} occ={}", bot.name, bot.guid, level,
		                botevent::devo::INC[kDevoRewardVia[best]].key, run.odEligible ? 1 : 0, run.odClaimed ? 1 : 0, run.odChestMask, s_od.dvOcc);
		return true;
	}
	if (run.ev == EventId::ORCS_FEEDING) {
		run.odPoints = odPoints(player);
		botlog::debug("[EVENT] feeding start bot='{}' guid={} points={} accessLeft={}s", bot.name, bot.guid, run.odPoints, odFeedAccessLeft(player));
	}
	if (run.ev == EventId::ORCS_GAMES || run.ev == EventId::ORCS_FEAST) {
		run.odFestive0 = player ? odFestive(player) : 0;
		botlog::debug("[EVENT] {} start bot='{}' guid={} lvl={} festive={} schnitzel={} feastCool={}s", botevent::eventName(run.ev), bot.name, bot.guid, level,
		                run.odFestive0, player ? odPoints(player) : -1, player ? odFeastCooldown(player) : -1);
	}
	if (run.ev == EventId::DEVO_GIRL || run.ev == EventId::DEVO_LAIR) {
		botlog::debug("[EVENT] {} start bot='{}' guid={} lvl={} voc={} maxHp={} stage={} sub='{}' wakes={}", botevent::eventName(run.ev), bot.name, bot.guid, level,
		                bot.vocationId, player ? player->getMaxHealth() : 0, s_od.dvStage, s_od.dvSub, s_od.dvWakes);
	}
	return true;
}

bool BotEngine::eventOdPerform(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player) {
	const int64_t now = OTSYS_TIME();
	const int64_t maxHp = player->getMaxHealth();
	const int32_t hpPct = maxHp > 0 ? static_cast<int32_t>(static_cast<int64_t>(player->getHealth()) * 100 / maxHp) : 100;
	const int32_t retreat = static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_RETREAT_HP_PCT));
	if (now < run.nextActMs && hpPct >= retreat) {
		return true;
	}
	run.nextActMs = now + 400;
	const auto ev = run.ev;
	const char* evn = botevent::eventName(ev);
	const Position here = bot.currentPos;
	const bool inCave = kOrCave.contains(toPt(here));
	const bool onIsland = kOrIsland.contains(toPt(here));
	if (onIsland && here.z == 7 && (bot.hasWalkTarget || run.leg == Leg::WALK)) { // standing to feed is not stuck
		orPushCelebrants(bot.guid, player, now, s_od.pushes);
	}

	// The creature being fought died (by this bot or another): count it once per run.
	std::shared_ptr<Creature> target = run.targetId ? g_game().getCreatureByID(run.targetId) : nullptr;
	const bool targetAlive = target && !target->isRemoved() && target->getHealth() > 0;
	if (run.targetId != 0 && !targetAlive) {
		run.kills++;
		const std::string nm = s_ev.mwcTarget[bot.guid];
		if (ev == EventId::ORCS_ISLAND) {
			s_od.islandKills++;
		} else if (ev == EventId::ORCS_FEEDING) {
			s_od.orgerKills++;
		} else if (ev == EventId::ORCS_SCHNITZEL) {
			s_od.spawnKills++;
		} else if (ev == EventId::DEVO_INCARNATION) {
			s_od.incKills[std::min<size_t>(run.site, 4)]++;
		} else if (ev == EventId::DEVO_LAIR) {
			s_od.lairKills[std::min<size_t>(static_cast<size_t>(botevent::devo::lairFoe(lower(nm))), 4)]++;
		}
		botlog::debug("[EVENT] kill bot='{}' guid={} ev={} target='{}' id={} kills={} at=({},{},{})", bot.name, bot.guid, evn, nm, run.targetId, run.kills,
		                run.corpsePos.x, run.corpsePos.y, run.corpsePos.z);
		eventStopAttack(bot, player);
		run.targetId = 0;
		run.engaged = false;
		target = nullptr;
	}

	auto approach = [&](const Position &goal, int32_t dist) {
		if (goal.z == bot.currentPos.z && evCheb(goal, bot.currentPos) <= 10) {
			if (player->listWalkDir.empty()) {
				goTo(bot, goal, dist);
			}
		} else if (now >= run.nextWalkMs) {
			run.nextWalkMs = now + 8000;
			eventWalkTo(bot, run, goal);
		}
	};
	// One step onto a walk-on teleport tile (the cave entry / exit) from next to it; 1 = the core moved the bot,
	// -1 = it did not (refused or blocked), 0 = still walking there.
	auto stepOnto = [&](const Position &tile, const char* what) -> int32_t {
		const int32_t d = evCheb(tile, bot.currentPos);
		if (tile.z != bot.currentPos.z || d > 1) {
			approach(tile, 1);
			return 0;
		}
		if (now - run.odStepMs < 2500) {
			return 0;
		}
		if (!player->listWalkDir.empty()) {
			player->listWalkDir.clear();
			player->stopEventWalk();
		}
		run.odStepMs = now;
		const Position from = bot.currentPos;
		g_game().internalMoveCreature(player, getDirectionTo(from, tile, false), FLAG_NOLIMIT);
		const Position landed = player->getPosition();
		const bool moved = landed.z != tile.z || evCheb(landed, tile) > 1;
		if (moved) {
			if (bot.fcState != FloorChangeState::NONE) {
				resetFloorChange(bot);
			} else {
				zForgetBotPlanHistory(bot.guid, "teleport");
			}
			bot.currentPos = landed;
			bot.lastPos = landed;
			s_od.stepOk++;
		} else {
			s_od.stepFails++;
			run.odStepFails++;
		}
		botlog::debug("[EVENT] od step bot='{}' guid={} ev={} what={} tile=({},{},{}) -> {} landed=({},{},{}) fails={}", bot.name, bot.guid, evn, what, tile.x, tile.y,
		                tile.z, moved ? "ok" : "fail", landed.x, landed.y, landed.z, run.odStepFails);
		return moved ? 1 : -1;
	};
	// The Feeding Grounds' other floor: down the nearest hole from z11 (a step onto it), up the nearest ladder
	// from z12 (used from next to it, ladder_up.lua). Always true: the bot acted this tick.
	auto changeFloor = [&](const char* why) -> bool {
		const Position link = orNearestLink(here);
		if (here.z == 11) {
			const int32_t r = stepOnto(link, "hole_down");
			if (r > 0) {
				s_od.holeDowns++;
				run.odStepFails = 0;
			} else if (r < 0) {
				s_od.floorFails++;
			}
			return true;
		}
		if (evCheb(link, here) > 1) {
			approach(link, 1);
			return true;
		}
		if (now - run.odStepMs < 2500) {
			return true;
		}
		run.odStepMs = now;
		if (!player->listWalkDir.empty()) {
			player->listWalkDir.clear();
			player->stopEventWalk();
		}
		const auto ladder = tileItemIf(link, isLadderId);
		Position landed = here;
		if (ladder) {
			const auto tile = g_game().map.getTile(link);
			g_actions().useItem(player, link, static_cast<uint8_t>(std::clamp(tile ? tile->getThingIndex(ladder) : 0, 0, 255)), ladder, false);
			landed = player->getPosition();
		}
		const bool up = landed.z < here.z;
		if (up) {
			if (bot.fcState != FloorChangeState::NONE) {
				resetFloorChange(bot);
			} else {
				zForgetBotPlanHistory(bot.guid, "teleport");
			}
			bot.currentPos = landed;
			bot.lastPos = landed;
			s_od.ladderUps++;
			run.odStepFails = 0;
		} else {
			s_od.floorFails++;
			run.odStepFails++;
		}
		botlog::debug("[EVENT] od step bot='{}' guid={} ev={} what=ladder_up why={} tile=({},{},{}) -> {} landed=({},{},{}) fails={}", bot.name, bot.guid, evn, why,
		                link.x, link.y, link.z, up ? "ok" : (ladder ? "fail" : "no_ladder"), landed.x, landed.y, landed.z, run.odStepFails);
		return true;
	};
	auto leave = [&](const char* why) {
		eventStopAttack(bot, player);
		run.targetId = 0;
		run.phase = Phase::LEAVE;
		run.lastAct = why;
		run.leaveTries = {};
		run.virtArriveMs = 0;
		botlog::debug("[EVENT] leave bot='{}' guid={} ev={} reason={} stayed={}s kills={} grinds={} picks={} feeds={} enters={} hp={}%", bot.name, bot.guid, evn, why,
		                (now - run.arrivedMs) / 1000, run.kills, run.odGrinds, run.odPicks, run.odFeeds, run.odEnters, hpPct);
		return true;
	};
	auto fail = [&](const char* why) {
		s_od.fails[why]++;
		botlog::debug("[EVENT] od fail bot='{}' guid={} ev={} reason={} at=({},{},{})", bot.name, bot.guid, evn, why, here.x, here.y, here.z);
		return leave(why);
	};
	// The nearest creature in view on the bot's floor that `prey` accepts; the one being fought keeps priority.
	auto pickTarget = [&](auto prey) -> std::shared_ptr<Creature> {
		if (target && targetAlive && target->getPosition().z == here.z && evCheb(target->getPosition(), here) <= 7) {
			return target;
		}
		std::shared_ptr<Creature> best;
		int32_t bestD = INT32_MAX;
		for (const auto &m : Spectators().find<Monster>(here, false, 7, 7, 5, 5)) {
			if (!m || m->isRemoved() || m->getHealth() <= 0 || m->getMaster() || m->getPosition().z != here.z || !prey(m)) {
				continue;
			}
			const int32_t dd = evCheb(m->getPosition(), here);
			if (dd < bestD) {
				bestD = dd;
				best = m;
			}
		}
		return best;
	};
	// The nearest item of `pred` on a tile in view on the bot's floor that no other bot fetches (claims).
	auto findItem = [&](bool (*pred)(uint16_t), int32_t radius, const botevent::Box &box) -> Position {
		if (run.odItemPos.x != 0 && now - run.odItemMs < 20000 && tileItemIf(run.odItemPos, pred)) {
			return run.odItemPos;
		}
		if (run.odItemPos.x != 0) {
			s_od.claims.erase(odTileKey(run.odItemPos));
			run.odItemPos = {};
		}
		Position best {};
		int32_t bestD = INT32_MAX;
		for (int32_t dx = -radius; dx <= radius; ++dx) {
			for (int32_t dy = -radius; dy <= radius; ++dy) {
				const Position p(static_cast<uint16_t>(here.x + dx), static_cast<uint16_t>(here.y + dy), here.z);
				if (!box.contains(toPt(p)) || std::max(std::abs(dx), std::abs(dy)) >= bestD) {
					continue;
				}
				const auto cl = s_od.claims.find(odTileKey(p));
				if (cl != s_od.claims.end() && cl->second != bot.guid) {
					continue;
				}
				if (tileItemIf(p, pred)) {
					best = p;
					bestD = std::max(std::abs(dx), std::abs(dy));
				}
			}
		}
		if (best.x != 0) {
			run.odItemPos = best;
			run.odItemMs = now;
			s_od.claims[odTileKey(best)] = bot.guid;
		}
		return best;
	};
	auto pickUp = [&](bool (*pred)(uint16_t), const char* what) {
		const Position p = run.odItemPos;
		if (p.x == 0) {
			return;
		}
		if (p.z != here.z || evCheb(p, here) > 1) {
			approach(p, 1);
			if (now - run.odItemMs > 15000) {
				s_od.pickFails++;
				if (s_od.pickFails <= 40 || s_od.pickFails % 200 == 0) {
					botlog::debug("[EVENT] od fail bot='{}' guid={} ev={} reason=pick_timeout item=({},{},{}) at=({},{},{}) total={}", bot.name, bot.guid, evn, p.x, p.y,
					                p.z, here.x, here.y, here.z, s_od.pickFails);
				}
				s_od.claims.erase(odTileKey(p));
				run.odItemPos = {};
			}
			return;
		}
		const auto tile = g_game().map.getTile(p);
		const auto item = tileItemIf(p, pred);
		s_od.claims.erase(odTileKey(p));
		run.odItemPos = {};
		if (!tile || !item) {
			return;
		}
		const auto rv = g_game().internalMoveItem(tile, player, INDEX_WHEREEVER, item, item->getItemCount(), nullptr, 0, player);
		if (rv == RETURNVALUE_NOERROR) {
			run.odPicks++;
			(ev == EventId::ORCS_SCHNITZEL ? s_od.grinderPicks : s_od.foodPicks)++;
			if (ev == EventId::ORCS_FEEDING && run.odFoodSinceMs == 0) {
				run.odFoodSinceMs = now;
			}
			botlog::debug("[EVENT] od pickup bot='{}' guid={} ev={} what={} at=({},{},{}) picks={}", bot.name, bot.guid, evn, what, p.x, p.y, p.z, run.odPicks);
		} else {
			s_od.pickFails++;
			if (rv == RETURNVALUE_NOTENOUGHROOM || rv == RETURNVALUE_NOTENOUGHCAPACITY) {
				// A full backpack or no capacity: a player would stop picking up, so does the bot (it hunts on).
				run.odNoRoom = true;
				s_od.pickNoRoom++;
			}
			if (s_od.pickFails <= 40 || s_od.pickFails % 200 == 0) {
				botlog::debug("[EVENT] od fail bot='{}' guid={} ev={} reason=pick_rv_{} item=({},{},{}) at=({},{},{}) total={}", bot.name, bot.guid, evn,
				                static_cast<int>(rv), p.x, p.y, p.z, here.x, here.y, here.z, s_od.pickFails);
			}
		}
		run.nextActMs = now + uniform_random(600, 1200);
	};
	auto patrol = [&](const Position* pts, size_t n) {
		Position goal = pts[run.patrolIdx % n];
		if (goal.z == here.z && evCheb(goal, here) <= 2) {
			run.patrolIdx++;
			goal = pts[run.patrolIdx % n];
		}
		// Not through approach(): its far branch has its own nextWalkMs throttle, which the line above had just
		// pushed into the future, so a node over 10 tiles away was never walked to (debug run: a feeding bot
		// stood 2 tiles from the cave landing for minutes).
		if (now >= run.nextWalkMs) {
			run.nextWalkMs = now + uniform_random(6000, 12000);
			if (goal.z == here.z && evCheb(goal, here) <= 10) {
				if (player->listWalkDir.empty()) {
					goTo(bot, goal, 2);
				}
			} else {
				eventWalkTo(bot, run, goal);
			}
		}
		return true;
	};

	// ---- The stages #121 skipped: the island's minigames, King Chuck's feast, the Devovorga girl and stage-3 lair ----
	if (ev == EventId::ORCS_GAMES || ev == EventId::ORCS_FEAST || ev == EventId::DEVO_GIRL || ev == EventId::DEVO_LAIR) {
		using botevent::orcsgames::Game;
		const auto pos3 = toPt(here);
		// Use a map item (a lever, a cask, a beam, a rod, a heap, a trap, the barrel, a plate) from where the bot stands.
		auto useOn = [&](const Position &pos, const std::shared_ptr<Item> &item) -> bool {
			const auto tile = g_game().map.getTile(pos);
			if (!tile || !item) {
				return false;
			}
			if (!player->listWalkDir.empty()) {
				player->listWalkDir.clear();
				player->stopEventWalk();
			}
			if (pos != here) {
				const auto dir = getDirectionTo(here, pos, false);
				if (player->getDirection() != dir) {
					botTurn(player, dir);
				}
			}
			return g_actions().useItem(player, pos, static_cast<uint8_t>(std::clamp(tile->getThingIndex(item), 0, 255)), item, false);
		};
		// Use a carried item on a map thing (the hammer on a head, an ingredient on the cauldron, the fork on the wagon).
		auto useWith = [&](const std::shared_ptr<Item> &tool, const Position &toPos, const std::shared_ptr<Item> &onItem, const std::shared_ptr<Creature> &onCreature) -> bool {
			if (!tool) {
				return false;
			}
			Position fromPos;
			uint8_t fromStack = 0;
			g_game().internalGetPosition(tool, fromPos, fromStack);
			const auto tile = g_game().map.getTile(toPos);
			int32_t sp = 0;
			if (tile) {
				sp = onCreature ? tile->getThingIndex(onCreature) : (onItem ? tile->getThingIndex(onItem) : 0);
			}
			if (toPos != here) {
				const auto dir = getDirectionTo(here, toPos, false);
				if (player->getDirection() != dir) {
					botTurn(player, dir);
				}
			}
			return g_actions().useItemEx(player, fromPos, toPos, static_cast<uint8_t>(std::clamp(sp, 0, 255)), tool, false, onCreature);
		};
		auto nextTo = [&](const Position &p) {
			return p.z == here.z && evCheb(p, here) <= 1;
		};
		auto stepIn = [&](const Position &tile, const char* what) -> int32_t {
			const int32_t r = stepOnto(tile, what);
			if (r > 0) {
				run.odStepFails = 0;
			}
			return r;
		};
		auto creaturesIn = [&](const botevent::Box &b, auto keep) {
			std::vector<std::shared_ptr<Creature>> out;
			const Position cpos(static_cast<uint16_t>((b.x0 + b.x1) / 2), static_cast<uint16_t>((b.y0 + b.y1) / 2), static_cast<uint8_t>(b.z0));
			const int32_t rx = (b.x1 - b.x0) / 2 + 1, ry = (b.y1 - b.y0) / 2 + 1;
			for (const auto &cr : Spectators().find<Creature>(cpos, false, rx, rx, ry, ry)) {
				if (cr && !cr->isRemoved() && cr->getHealth() > 0 && b.contains(toPt(cr->getPosition())) && keep(cr)) {
					out.push_back(cr);
				}
			}
			return out;
		};
		auto named = [](const char* n) {
			return [n](const std::shared_ptr<Creature> &cr) { return lower(cr->getName()) == n; };
		};
		auto nearestOf = [&](const std::vector<std::shared_ptr<Creature>> &v) -> std::shared_ptr<Creature> {
			std::shared_ptr<Creature> best;
			int32_t bestD = INT32_MAX;
			for (const auto &cr : v) {
				const int32_t d = evCheb(cr->getPosition(), here);
				if (cr->getPosition().z == here.z && d < bestD) {
					bestD = d;
					best = cr;
				}
			}
			return best;
		};
		// Event bots (this run's kind) standing in `b`, with their guids (the team / the queue).
		auto teamIn = [&](const botevent::Box &b, auto runOk) {
			std::vector<uint32_t> team;
			for (const auto &cr : creaturesIn(b, [](const std::shared_ptr<Creature> &x) { return x->getPlayer() != nullptr; })) {
				const auto p = cr->getPlayer();
				if (!p->isBotPlayer()) {
					continue;
				}
				const auto it = eventRuns_.find(p->getGUID());
				if (it != eventRuns_.end() && it->second.ev == ev && runOk(it->second)) {
					team.push_back(p->getGUID());
				}
			}
			return team;
		};
		auto actLog = [&](Act a, const char* why, const std::string &extra) {
			if (run.lastAct != botevent::actName(a)) {
				run.lastAct = botevent::actName(a);
				castLog(bot, fmt::format("EVENT: {} ({})", run.lastAct, why));
				botlog::debug("[EVENT] act bot='{}' guid={} ev={} act={} why={} hp={}% {} at=({},{},{})", bot.name, bot.guid, evn, run.lastAct, why, hpPct, extra, here.x,
				                here.y, here.z);
			}
		};
		auto release = [&]() {
			if (run.odLanePos.x != 0) {
				s_od.claims.erase(odTileKey(run.odLanePos));
				run.odLanePos = {};
			}
		};
		auto claim = [&](const Position &p) {
			if (run.odLanePos != p) {
				release();
				run.odLanePos = p;
				s_od.claims[odTileKey(p)] = bot.guid;
			}
		};

		// ======================================== the minigames ========================================
		if (ev == EventId::ORCS_GAMES) {
			const bool onPlat = kWhPlat.contains(pos3), inField = kWhField.contains(pos3);
			const bool inRoom = kSaRoom.contains(pos3), atBooth = kSaBooths.contains(pos3) && here.y == 31073;
			const bool inLobby = kRcLobby.contains(pos3), onTrack = kRcTrack.contains(pos3);
			const Game g = run.odGame < botevent::orcsgames::GAMES ? static_cast<Game>(run.odGame) : Game::COUNT;
			const size_t gi = static_cast<size_t>(g);
			const char* gn = botevent::orcsgames::gameName(g);
			auto gameDone = [&](const char* how) {
				const int64_t delta = odFestive(player) - run.odGameFestive;
				if (delta > 0) {
					s_od.gWin[gi]++;
					s_od.gamePoints += static_cast<uint64_t>(delta);
				}
				botlog::debug("[EVENT] game end bot='{}' guid={} game={} how={} points=+{} hits={} eats={} nails={} casts={} sec={}", bot.name, bot.guid, gn, how, delta,
				                run.odHits, run.odEats, run.odNails, run.odCasts, (now - run.odGameMs) / 1000);
				release();
				run.odGameTries[gi]++;
				run.odGame = 255;
				run.odGameStep = 0;
				run.odGames++;
				run.talkStep = 0;
				run.nextActMs = now + uniform_random(1500, 4000);
				return true;
			};
			auto gameFail = [&](const char* why) {
				s_od.gFail[gi]++;
				s_od.gameFails[fmt::format("{}_{}", gn, why)]++;
				botlog::debug("[EVENT] game fail bot='{}' guid={} game={} reason={} step={} at=({},{},{})", bot.name, bot.guid, gn, why, run.odGameStep, here.x, here.y,
				                here.z);
				return gameDone(why);
			};
			// The lane's real players: its queue room, its round, its entry teleport (the owner's lane rule).
			std::string who;
			int32_t real = 0;
			if (g == Game::WHACK) {
				real = odRealIn(kWhPlat, &who) + odRealIn(kWhField, &who) + odRealIn(odAround(kWhEntry, 2), &who);
			} else if (g == Game::SAUSAGE) {
				real = odRealIn(kSaRoom, &who) + odRealIn(kSaBooths, &who) + odRealIn(odAround(kSaEntry, 2), &who);
			} else if (g == Game::RACE) {
				real = odRealIn(kRcLobby, &who) + odRealIn(kRcTrack, &who) + odRealIn(odAround(kRcEntry, 2), &who);
			} else if (g != Game::COUNT && run.odLanePos.x != 0) {
				real = odRealIn(odAround(run.odLanePos, g == Game::FISHING ? 3 : 2), &who);
			}
			const bool inRound = (g == Game::WHACK && inField) || (g == Game::SAUSAGE && atBooth) || (g == Game::RACE && onTrack);
			botevent::Ctx gc;
			gc.active = eventRunActive(run);
			gc.hpPct = hpPct;
			gc.retreatHpPct = retreat;
			gc.performLeftMs = run.performUntilMs - now;
			gc.gameOn = inRound || (g == Game::HAMMER && run.odGameStep == 1); // a Superdrunk bot nails before it goes
			gc.gamePicked = g != Game::COUNT;
			gc.gamesDone = run.odGamesDone;
			gc.laneYield = g != Game::COUNT && botevent::orcsgames::mustYield(real > 0, inRound, true);
			const auto d = botevent::decide(botevent::strategyFor(ev, 1), gc);
			// Out of a closed area first (the whack platform, the contest room, the race lobby: teleport-only rooms) when
			// the bot has no game there any more, whatever comes next.
			const bool closedHere = onPlat || inRoom || inLobby;
			const bool gameHere = (g == Game::WHACK && (onPlat || inField)) || (g == Game::SAUSAGE && (inRoom || atBooth)) || (g == Game::RACE && (inLobby || onTrack));
			if (d.act != Act::RETREAT && d.act != Act::LEAVE && closedHere && !gameHere) {
				actLog(Act::LEAVE, "exit_room", fmt::format("game={}", gn));
				if (onPlat) {
					stepIn(kWhExit, "whack_exit");
				} else if (inRoom) {
					stepIn(kSaExit, "sausage_exit");
				} else {
					stepIn(kRcExit, "race_exit");
				}
				if (run.odStepFails >= 6) {
					return fail("room_exit_stuck");
				}
				return true;
			}
			actLog(d.act, d.why, fmt::format("game={} step={} real={} games={}", gn, run.odGameStep, real, run.odGames));
			switch (d.act) {
				case Act::RETREAT:
					s_od.fails["low_hp"]++;
					release();
					return leave(d.why);
				case Act::LEAVE:
					release();
					if (std::strcmp(d.why, "games_done") == 0) {
						s_od.gamesDone++;
					}
					return leave(d.why);
				case Act::YIELD: {
					// Hand the lane back: drop the game (not again this run); a queue room is left on the next ticks.
					s_od.laneYields++;
					run.odYields++;
					const char* where = (onPlat || inRoom || inLobby) ? "queue_room" : (run.odLanePos.x != 0 ? "lane_item" : "heading");
					botlog::debug("[EVENT] lane yield bot='{}' guid={} ev=orcs_games game={} real='{}' where={} step={} total={}", bot.name, bot.guid, gn, who, where,
					                run.odGameStep, s_od.laneYields);
					s_od.gSkipReal[gi]++;
					release();
					run.odGameTries[gi] = 9;
					run.odGame = 255;
					run.odGameStep = 0;
					return true;
				}
				case Act::SEARCH: {
					// The next game (orcsgames::pickGame): the core's cooldowns, the lanes' real players, the queues.
					std::array<botevent::orcsgames::GameIn, botevent::orcsgames::GAMES> in {};
					std::string realWho;
					const auto botsOn = [&](Game gg, const botevent::Box &b) {
						return static_cast<int32_t>(teamIn(b, [gg](const EventRun &r) { return r.odGame == static_cast<uint8_t>(gg); }).size());
					};
					for (size_t i = 0; i < botevent::orcsgames::GAMES; ++i) {
						in[i].cooldownSec = odGameCooldown(player, static_cast<Game>(i));
						in[i].tries = run.odGameTries[i];
					}
					auto &hm = in[static_cast<size_t>(Game::HAMMER)];
					hm.open = !s_od.casks.empty() && !s_od.beams.empty();
					hm.realWants = hm.open && odNearestFree(s_od.casks, here, bot.guid, 2, odCaskFull).x == 0 && odNearestFree(s_od.beams, here, bot.guid, 2, odBeamUp).x == 0;
					auto &wh = in[static_cast<size_t>(Game::WHACK)];
					wh.realWants = odRealIn(kWhPlat, &realWho) + odRealIn(kWhField, &realWho) + odRealIn(odAround(kWhEntry, 2), &realWho) > 0;
					wh.running = !creaturesIn(kWhField, [](const std::shared_ptr<Creature> &x) { return x->getPlayer() != nullptr; }).empty();
					auto &sa = in[static_cast<size_t>(Game::SAUSAGE)];
					sa.realWants = odRealIn(kSaRoom, &realWho) + odRealIn(kSaBooths, &realWho) + odRealIn(odAround(kSaEntry, 2), &realWho) > 0;
					sa.running = !creaturesIn(kSaBooths, [](const std::shared_ptr<Creature> &x) { return x->getPlayer() != nullptr; }).empty();
					sa.botsWaiting = botsOn(Game::SAUSAGE, kSaRoom);
					auto &rc = in[static_cast<size_t>(Game::RACE)];
					rc.realWants = odRealIn(kRcLobby, &realWho) + odRealIn(kRcTrack, &realWho) + odRealIn(odAround(kRcEntry, 2), &realWho) > 0;
					rc.running = !creaturesIn(kRcTrack, [](const std::shared_ptr<Creature> &x) { const auto n = lower(x->getName()); return n == "food wagon" || n == "used food wagon"; }).empty();
					auto &fi = in[static_cast<size_t>(Game::FISHING)];
					fi.open = !s_od.rods.empty();
					fi.needBait = player->getItemTypeCount(kFiWorm) + player->getItemTypeCount(kFiTiny) + player->getItemTypeCount(kFiSmall) == 0 && player->getMoney() < 10;
					for (size_t i = 0; i < botevent::orcsgames::GAMES; ++i) {
						if (in[i].realWants && in[i].cooldownSec <= 0 && in[i].tries < 1) {
							s_od.gSkipReal[i]++; // a lane a real player has is never picked
							if (s_od.gSkipReal[i] <= 200 || s_od.gSkipReal[i] % 100 == 0) {
								botlog::debug("[EVENT] lane skip bot='{}' guid={} ev=orcs_games game={} real='{}' total={}", bot.name, bot.guid,
								                botevent::orcsgames::gameName(static_cast<Game>(i)), realWho, s_od.gSkipReal[i]);
							}
						}
					}
					const Game pick = botevent::orcsgames::pickGame(in, static_cast<uint32_t>(uniform_random(0, INT32_MAX - 1)));
					if (pick == Game::COUNT) {
						run.odGamesDone = true;
						botlog::debug("[EVENT] game none bot='{}' guid={} cool={},{},{},{} real={}{}{}{} games={}", bot.name, bot.guid, in[0].cooldownSec, in[1].cooldownSec,
						                in[2].cooldownSec, in[3].cooldownSec, in[0].realWants ? 1 : 0, in[1].realWants ? 1 : 0, in[2].realWants ? 1 : 0,
						                in[3].realWants ? 1 : 0, run.odGames);
						return true;
					}
					run.odGame = static_cast<uint8_t>(pick);
					run.odGameStep = 0;
					run.odGameMs = now;
					run.odWaitMs = now;
					run.odGameFestive = odFestive(player);
					run.odHits = run.odEats = run.odNails = run.odCasts = 0;
					run.odSipMs.clear();
					run.odHammerRound = -1;
					run.talkStep = 0;
					s_od.gPick[static_cast<size_t>(pick)]++;
					botlog::debug("[EVENT] game pick bot='{}' guid={} game={} sausageWaiting={} running={}{}{} festive={}", bot.name, bot.guid,
					                botevent::orcsgames::gameName(pick), sa.botsWaiting, wh.running ? 1 : 0, sa.running ? 1 : 0, rc.running ? 1 : 0, run.odGameFestive);
					return true;
				}
				case Act::PLAY:
					break;
				default:
					return true;
			}
			if (now - run.odGameMs > 300000) {
				return gameFail("timeout"); // no game takes 5 minutes (the queue waits are 2 at most)
			}
			// ---------- Whack the Orc (orcsoberfest_whack.lua)
			if (g == Game::WHACK) {
				if (run.odGameStep == 0) {
					if (onPlat) {
						run.odGameStep = 1;
						run.odWaitMs = now;
					} else if (stepIn(kWhEntry, "whack_entry") < 0 && run.odStepFails >= 6) {
						return gameFail("entry_stuck");
					}
					return true;
				}
				if (run.odGameStep == 1) {
					if (inField) {
						run.odGameStep = 2;
						return true;
					}
					if (!creaturesIn(kWhField, [](const std::shared_ptr<Creature> &x) { return x->getPlayer() != nullptr; }).empty()) {
						return now - run.odWaitMs > 45000 ? gameFail("busy") : true; // someone else's round
					}
					if (!nextTo(kWhLever) || !kWhPlat.contains(pos3)) {
						approach(kWhLever, 1);
						return now - run.odWaitMs > 40000 ? gameFail("lever_unreachable") : true;
					}
					if (odRealIn(kWhPlat) + odRealIn(kWhField) + odRealIn(odAround(kWhEntry, 2)) > 0) {
						s_od.laneViolations++; // never reached: the YIELD above runs first (kept as the closed-loop guard)
						return true;
					}
					useOn(kWhLever, odItemOf(kWhLever, { 8911, 8912 }));
					run.nextActMs = now + uniform_random(700, 1200);
					if (kWhField.contains(toPt(player->getPosition()))) {
						bot.currentPos = player->getPosition();
						bot.lastPos = bot.currentPos;
						run.odGameStep = 2;
						run.odRoundMs = now;
						s_od.gStart[gi]++;
						s_od.laneTakes++;
						botlog::debug("[EVENT] lane take bot='{}' guid={} ev=orcs_games game=whack realNear=0 total={}", bot.name, bot.guid, s_od.laneTakes);
						return true;
					}
					return gameFail(odGameCooldown(player, g) > 0 ? "cooldown" : "lever_refused");
				}
				if (run.odGameStep == 2) {
					if (!inField) {
						run.odGameStep = 3; // the round is over: the core put the bot back on the platform
						return gameDone("round_over");
					}
					auto hammer = g_game().findItemOfType(player, kWhHammerId, true, -1);
					if (!hammer) {
						Position hp {};
						for (int32_t x = kWhField.x0; x <= kWhField.x1 && hp.x == 0; ++x) {
							for (int32_t y = kWhField.y0; y <= kWhField.y1 && hp.x == 0; ++y) {
								const Position p(static_cast<uint16_t>(x), static_cast<uint16_t>(y), 7);
								if (tileHasItemId(p, kWhHammerId)) {
									hp = p;
								}
							}
						}
						if (hp.x == 0) {
							return true;
						}
						if (!nextTo(hp)) {
							approach(hp, 1);
							return true;
						}
						const auto tile = g_game().map.getTile(hp);
						const auto item = odItemOf(hp, { kWhHammerId });
						if (tile && item) {
							g_game().internalMoveItem(tile, player, INDEX_WHEREEVER, item, 1, nullptr, 0, player);
						}
						run.nextActMs = now + uniform_random(300, 600);
						return true;
					}
					std::vector<botevent::orcsgames::Head> heads;
					for (int32_t x = kWhField.x0; x <= kWhField.x1; ++x) {
						for (int32_t y = kWhField.y0; y <= kWhField.y1; ++y) {
							const Position p(static_cast<uint16_t>(x), static_cast<uint16_t>(y), 7);
							if (tileHasItemId(p, kWhOrc)) {
								heads.push_back({ toPt(p), false });
							} else if (tileHasItemId(p, kWhCat)) {
								heads.push_back({ toPt(p), true });
							}
						}
					}
					const int32_t hi = botevent::orcsgames::whackPick(heads, pos3);
					if (hi < 0) {
						return true;
					}
					const Position hp = toPos(heads[static_cast<size_t>(hi)].p);
					if (!nextTo(hp)) {
						if (player->listWalkDir.empty()) {
							goTo(bot, hp, 1);
						}
						return true;
					}
					const auto head = odItemOf(hp, { kWhOrc }); // checked again right before the swing: never a cat
					if (head && now >= run.odUseMs) {
						useWith(hammer, hp, head, nullptr);
						run.odHits++;
						s_od.whackHits++;
						run.odUseMs = now + uniform_random(250, 600);
						run.nextActMs = run.odUseMs;
					}
					return true;
				}
				return gameDone("round_over");
			}
			// ---------- the Sausage Eating Contest (orcsoberfest_sausage.lua)
			if (g == Game::SAUSAGE) {
				if (run.odGameStep == 0) {
					if (inRoom || atBooth) {
						run.odGameStep = atBooth ? 2 : 1;
						run.odWaitMs = now;
					} else if (stepIn(kSaEntry, "sausage_entry") < 0 && run.odStepFails >= 6) {
						return gameFail("entry_stuck");
					}
					return true;
				}
				if (run.odGameStep == 1) {
					if (atBooth) {
						run.odGameStep = 2;
						run.odRoundMs = now;
						return true;
					}
					if (!creaturesIn(kSaBooths, [](const std::shared_ptr<Creature> &x) { return x->getPlayer() != nullptr; }).empty()) {
						return now - run.odWaitMs > 90000 ? gameFail("busy") : true; // a contest without us is on
					}
					const auto team = teamIn(kSaRoom, [](const EventRun &r) { return r.odGame == static_cast<uint8_t>(Game::SAUSAGE); });
					const bool lowest = botevent::feast::fetcher(bot.guid, team);
					if (botevent::orcsgames::sausagePull(static_cast<int32_t>(team.size()), odRealIn(kSaRoom), lowest)) {
						if (!nextTo(kSaLever) || !kSaRoom.contains(pos3)) {
							approach(kSaLever, 1);
							return true;
						}
						useOn(kSaLever, odItemOf(kSaLever, { 8911, 8912 }));
						run.nextActMs = now + uniform_random(700, 1200);
						if (kSaBooths.contains(toPt(player->getPosition()))) {
							s_od.laneTakes++;
							botlog::debug("[EVENT] lane take bot='{}' guid={} ev=orcs_games game=sausage team={} realNear=0 total={}", bot.name, bot.guid, team.size(),
							                s_od.laneTakes);
						} else {
							return gameFail("lever_refused");
						}
						return true;
					}
					if (now - run.odWaitMs > botevent::orcsgames::SAUSAGE_WAIT_MS) {
						return gameFail("no_team");
					}
					return true;
				}
				if (run.odGameStep == 2) {
					if (!atBooth) {
						return gameDone("contest_over"); // out, or the contest is over (the core moves everyone back)
					}
					if (run.odRoundMs == 0 || run.odEats == 0) {
						if (run.odRoundMs == 0) {
							run.odRoundMs = now;
						}
						if (run.odEats == 0 && run.odHits == 0) {
							s_od.gStart[gi]++;
							run.odHits = 1; // seated: counted once
						}
					}
					const Position plate(here.x, 31072, 7);
					const auto sausage = odItemOf(plate, { 32015, 32016, 32017, 32018, 32019 });
					if (!sausage) {
						run.odUseMs = 0;
						return true;
					}
					if (run.odUseMs == 0) {
						run.odUseMs = now + uniform_random(700, 2500); // the reaction to a new sausage
						return true;
					}
					if (now < run.odUseMs) {
						return true;
					}
					useOn(plate, sausage);
					if (odItemOf(plate, { 32014 })) {
						run.odEats++;
						s_od.sausageEats++;
					} else {
						s_od.sausageFull++; // "You are full." (the core's 1200 s regeneration cap)
					}
					run.odUseMs = now + 3000;
					return true;
				}
				return gameDone("contest_over");
			}
			// ---------- the Great Food Race (orcsoberfest_race.lua)
			if (g == Game::RACE) {
				if (run.odGameStep == 0) {
					if (inLobby || onTrack) {
						run.odGameStep = onTrack ? 2 : 1;
						run.odWaitMs = now;
					} else if (stepIn(kRcEntry, "race_entry") < 0 && run.odStepFails >= 6) {
						return gameFail("entry_stuck");
					}
					return true;
				}
				const auto wagons = [&]() {
					return creaturesIn(kRcTrack, [](const std::shared_ptr<Creature> &x) {
						const auto n = lower(x->getName());
						return n == "food wagon" || n == "used food wagon";
					});
				};
				if (run.odGameStep == 1) {
					if (onTrack) {
						run.odGameStep = 2;
						run.odRoundMs = now;
						s_od.gStart[gi]++;
						return true;
					}
					if (!wagons().empty()) {
						return now - run.odWaitMs > 100000 ? gameFail("busy") : true;
					}
					const auto team = teamIn(kRcLobby, [](const EventRun &r) { return r.odGame == static_cast<uint8_t>(Game::RACE); });
					const bool lowest = botevent::feast::fetcher(bot.guid, team);
					// the lowest-guid bot pulls once the others had a moment to come in (up to 3 race at once)
					if (lowest && (team.size() >= 3 || now - run.odWaitMs > 12000)) {
						if (!nextTo(kRcLever) || !kRcLobby.contains(pos3)) {
							approach(kRcLever, 1);
							return now - run.odWaitMs > 60000 ? gameFail("lever_unreachable") : true;
						}
						if (odRealIn(kRcLobby) + odRealIn(kRcTrack) > 0) {
							s_od.laneViolations++;
							return true;
						}
						useOn(kRcLever, odItemOf(kRcLever, { 8911, 8912 }));
						run.nextActMs = now + uniform_random(700, 1200);
						if (kRcTrack.contains(toPt(player->getPosition()))) {
							s_od.laneTakes++;
							botlog::debug("[EVENT] lane take bot='{}' guid={} ev=orcs_games game=race team={} realNear=0 total={}", bot.name, bot.guid, team.size(),
							                s_od.laneTakes);
							return true;
						}
						return gameFail(odGameCooldown(player, g) > 0 ? "cooldown" : "lever_refused");
					}
					return now - run.odWaitMs > 120000 ? gameFail("no_pull") : true;
				}
				if (run.odGameStep == 2) {
					if (!onTrack) {
						return gameDone("race_over");
					}
					std::shared_ptr<Creature> wagon;
					for (const auto &sm : player->getSummons()) {
						const auto n = sm ? lower(sm->getName()) : std::string();
						if (n == "food wagon" || n == "used food wagon") {
							wagon = sm;
						}
					}
					auto fork = g_game().findItemOfType(player, kRcFork, true, -1);
					if (!fork && run.odCasts == 0) {
						// the Orger Fork lies between the racer and its wagon at the start
						for (int32_t dx = -2; dx <= 2 && !fork; ++dx) {
							for (int32_t dy = -2; dy <= 2 && !fork; ++dy) {
								const Position p(static_cast<uint16_t>(here.x + dx), static_cast<uint16_t>(here.y + dy), here.z);
								if (const auto f = odItemOf(p, { kRcFork }); f && s_od.claims.find(odTileKey(p)) == s_od.claims.end()) {
									if (!nextTo(p)) {
										approach(p, 1);
										return true;
									}
									const auto tile = g_game().map.getTile(p);
									if (tile) {
										g_game().internalMoveItem(tile, player, INDEX_WHEREEVER, f, 1, nullptr, 0, player);
									}
									run.odCasts = 1; // one look for the fork per race
									return true;
								}
							}
						}
						run.odCasts = 1;
					}
					if (wagon) {
						const Position wp = wagon->getPosition();
						if (wp.x >= RC_FINISH_X && run.odNails == 0) {
							run.odNails = 1;
							s_od.raceFinish++;
						}
						const bool used = lower(wagon->getName()) == "used food wagon";
						const bool slowed = wagon->getSpeed() < wagon->getBaseSpeed();
						if (fork && botevent::orcsgames::raceFork(true, used, slowed) && evCheb(wp, here) <= 1 && now >= run.odUseMs) {
							useWith(fork, wp, nullptr, wagon);
							s_od.raceForks++;
							run.odUseMs = now + 10000;
							return true;
						}
						if (evCheb(wp, here) > 4 || wp.z != here.z) {
							return true; // let the wagon catch up (it follows its racer)
						}
					}
					bool walked = false;
					if (here.x < RC_FINISH_X + 4 && player->listWalkDir.empty()) {
						const Position goal(static_cast<uint16_t>(std::min<int32_t>(here.x + 5, kRcTrack.x1 - 1)), static_cast<uint16_t>(std::clamp<int32_t>(here.y, 31061, 31067)), 10);
						walked = goTo(bot, goal, 1);
					}
					if (now - run.odWaitMs >= 8000) {
						run.odWaitMs = now;
						const Position wp = wagon ? wagon->getPosition() : Position();
						botlog::debug("[EVENT] race tick bot='{}' guid={} at=({},{},{}) wagon=({},{},{}) name='{}' speed={}/{} fork={} walked={} sec={}", bot.name, bot.guid,
						                here.x, here.y, here.z, wp.x, wp.y, wp.z, wagon ? wagon->getName() : std::string("-"), wagon ? wagon->getSpeed() : 0,
						                wagon ? wagon->getBaseSpeed() : 0, fork ? 1 : 0, walked ? 1 : 0, (now - run.odRoundMs) / 1000);
					}
					return true;
				}
				return gameDone("race_over");
			}
			// ---------- Hammerschlagen (orcsoberfest_hammer.lua): 3 sips within 20 s = Superdrunk, then a nailing beam
			if (g == Game::HAMMER) {
				std::erase_if(run.odSipMs, [now](int64_t t) { return now - t > 20000; });
				if (run.odHammerRound < 0) {
					run.odHammerRound = static_cast<int32_t>(std::llround(odKv(player, "orcsoberfest", "hammer", "round")));
				}
				if (run.odGameStep == 0) {
					if (run.odSipMs.size() >= 3) {
						run.odGameStep = 1;
						release();
						return true;
					}
					if (run.odLanePos.x == 0 || !odCaskFull(run.odLanePos)) {
						const Position c2 = odNearestFree(s_od.casks, here, bot.guid, 2, odCaskFull);
						if (c2.x == 0) {
							return now - run.odGameMs > 60000 ? gameFail("no_cask") : true;
						}
						claim(c2);
					}
					if (!nextTo(run.odLanePos)) {
						approach(run.odLanePos, 1);
						return true;
					}
					if (now < run.odUseMs) {
						return true;
					}
					useOn(run.odLanePos, odItemOf(run.odLanePos, { kHmCaskFull[0], kHmCaskFull[1] }));
					run.odSipMs.push_back(now);
					s_od.hammerSips++;
					if (run.odSipMs.size() == 1 && run.odNails == 0) {
						s_od.gStart[gi]++;
					}
					run.odUseMs = now + uniform_random(1200, 2200);
					return true;
				}
				if (run.odGameStep == 1) {
					if (run.odSipMs.empty()) {
						run.odGameStep = 0; // Superdrunk wore off before a beam: drink again
						return true;
					}
					if (run.odLanePos.x == 0 || !odBeamUp(run.odLanePos)) {
						const Position b2 = odNearestFree(s_od.beams, here, bot.guid, 2, odBeamUp);
						if (b2.x == 0) {
							return true;
						}
						claim(b2);
					}
					if (!nextTo(run.odLanePos)) {
						approach(run.odLanePos, 1);
						return true;
					}
					if (now < run.odUseMs) {
						return true;
					}
					useOn(run.odLanePos, odItemOf(run.odLanePos, { kHmBeam }));
					run.odUseMs = now + uniform_random(900, 1600);
					const int32_t roundNow = static_cast<int32_t>(std::llround(odKv(player, "orcsoberfest", "hammer", "round")));
					const bool cool = odGameCooldown(player, g) > 0;
					if (roundNow != run.odHammerRound || cool) {
						run.odHammerRound = roundNow;
						run.odNails++;
						s_od.hammerNails++;
						release();
						if (cool) {
							return gameDone("three_beams");
						}
						return true;
					}
					run.odSipMs.clear(); // "not drunk enough": three more sips
					run.odGameStep = 0;
					s_od.gameFails["hammer_not_drunk"]++;
					return true;
				}
				return gameDone("three_beams");
			}
			// ---------- bass fishing (orcsoberfest_prizes.lua): Xaver's worms, then the rods by bait
			if (g == Game::FISHING) {
				const int32_t worms = static_cast<int32_t>(player->getItemTypeCount(kFiWorm)), tiny = static_cast<int32_t>(player->getItemTypeCount(kFiTiny)),
							  small = static_cast<int32_t>(player->getItemTypeCount(kFiSmall));
				if (worms + tiny + small == 0) {
					if (run.odNails >= 1 && run.talkStep == 0) {
						return gameDone("no_bait"); // bought once this game already (odNails = Xaver purchases here)
					}
					// buy 10 worms (1 gp each, Xaver's shop window, the stock purchase)
					// Xaver where he stands now (an NPC walks a little), else his spawn
					Position xaver = kXaver;
					for (const auto &cr : Spectators().find<Npc>(kXaver, false, 6, 6, 6, 6)) {
						if (cr && strcasecmp(cr->getName().c_str(), "Xaver") == 0) {
							xaver = cr->getPosition();
							break;
						}
					}
					if (here.z != xaver.z || evCheb(here, xaver) > 4) { // the npc handler's talkRange is 4
						// same floor: goToClosest, as close as a path goes, at most 4. He stands on a raised stall behind a
						// counter: the nearest walkable tile is 4 off (a3 screenshot); a walk to 3 never arrived (a1-a3).
						if (here.z == xaver.z && evCheb(here, xaver) <= 48) {
							if (player->listWalkDir.empty() && now >= run.nextWalkMs) {
								run.nextWalkMs = now + 2500;
								goToClosest(bot, xaver, 4);
							}
						} else {
							approach(xaver, 4);
						}
						return now - run.odGameMs > 90000 ? gameFail("xaver_unreachable") : true;
					}
					if (now < run.talkAtMs) {
						return true;
					}
					if (run.talkStep == 0) {
						botSayLocal(player, "hi");
						run.talkStep = 1;
						run.talkAtMs = now + uniform_random(2000, 3500);
					} else if (run.talkStep == 1) {
						botSayToNpc(player, "worms");
						run.talkStep = 2;
						run.talkAtMs = now + uniform_random(1500, 2500);
					} else {
						g_game().playerBuyItem(player->getID(), kFiWorm, 1, 10, false, false);
						const int32_t got = static_cast<int32_t>(player->getItemTypeCount(kFiWorm));
						botSayToNpc(player, "bye");
						run.talkStep = 0;
						s_od.wormsBought += static_cast<uint64_t>(std::max(0, got));
						botlog::debug("[EVENT] game worms bot='{}' guid={} bought={} money={}", bot.name, bot.guid, got, player->getMoney());
						run.odNails++;
						if (got == 0) {
							return gameFail("no_worms");
						}
					}
					return true;
				}
				if (run.odCasts >= 5) {
					return gameDone("five_casts");
				}
				const uint8_t kind = small > 0 ? 3 : (tiny > 0 ? 2 : 1);
				if (run.odLanePos.x == 0 || !odRodHandle(run.odLanePos, kind)) {
					Position best {};
					int32_t bestD = INT32_MAX;
					for (const auto &p : s_od.rods) {
						if (p.z != here.z || evCheb(p, here) >= bestD || !odRodHandle(p, kind)) {
							continue;
						}
						const auto cl = s_od.claims.find(odTileKey(p));
						if ((cl != s_od.claims.end() && cl->second != bot.guid) || odRealIn(odAround(p, 3)) > 0) {
							continue;
						}
						best = p;
						bestD = evCheb(p, here);
					}
					if (best.x == 0) {
						return now - run.odGameMs > 120000 ? gameFail("no_rod") : true;
					}
					claim(best);
				}
				if (!nextTo(run.odLanePos)) {
					approach(run.odLanePos, 1);
					return true;
				}
				if (now < run.odUseMs) {
					return true;
				}
				const int32_t before = tiny + small + static_cast<int32_t>(player->getItemTypeCount(kFiBass));
				if (run.odCasts == 0) {
					s_od.gStart[gi]++;
				}
				useOn(run.odLanePos, odRodHandle(run.odLanePos, kind));
				run.odCasts++;
				s_od.fishCasts++;
				const int32_t after = static_cast<int32_t>(player->getItemTypeCount(kFiTiny) + player->getItemTypeCount(kFiSmall) + player->getItemTypeCount(kFiBass));
				if (after > before - (kind > 1 ? 1 : 0)) {
					s_od.fishCatches++;
				}
				release(); // the rod has its cloth for 15 s now: the next cast takes another, or this one later
				run.odUseMs = now + uniform_random(2500, 5000);
				return true;
			}
			return true;
		}

		// ======================================== King Chuck's feast ========================================
		if (ev == EventId::ORCS_FEAST) {
			const auto &fv = odFeast(now);
			const bool inLobby = kFtLobbyBox.contains(pos3), inArena = kFtArena.contains(pos3);
			std::string who;
			const int32_t real = odRealIn(kFtLobbyBox, &who) + odRealIn(kFtArena, &who) + odRealIn(odAround(kOrFeast, 2), &who);
			const bool inRound = inArena && fv.on;
			if (inRound) {
				// #feast-wins: decide every engine tick while the round runs (standing bots used to wait ~1 s between decisions)
				s_evFastTickUntil[bot.guid] = now + 1500;
				if (run.odLastDecMs != 0 && now - run.odLastDecMs < 5000) {
					s_od.feastDecisions++;
					if (now - run.odLastDecMs > 450) {
						s_od.feastSlowDecisions++;
					}
				}
				run.odLastDecMs = now;
			} else {
				run.odLastDecMs = 0;
			}
			if (run.odFeasts > 0 && inLobby && fv.on && run.odGameStep != 9) {
				run.odGameStep = 9; // thrown out by the angry king (3 hits) while the others feast on
				s_od.thrownOut++;
			}
			if (run.odFeasts > 0 && !inArena && run.odGameFestive != -1) {
				const int64_t delta = odFestive(player) - run.odGameFestive;
				s_od.feastPoints += static_cast<uint64_t>(std::max<int64_t>(0, delta));
				(delta >= 100 ? s_od.feastWon : s_od.feastOther)++;
				botlog::debug("[EVENT] feast end bot='{}' guid={} result={} points=+{} lastStage={} sec={}", bot.name, bot.guid, delta >= 100 ? "won" : "other", delta,
				                run.odHammerRound, (now - run.odRoundMs) / 1000);
				run.odGameFestive = -1;
			}
			botevent::Ctx fc;
			fc.active = eventRunActive(run);
			fc.hpPct = hpPct;
			fc.retreatHpPct = retreat;
			fc.performLeftMs = run.performUntilMs - now;
			fc.atWork = inLobby || inArena;
			fc.gameOn = inRound;
			fc.workDone = run.odFeasts > 0 && !inArena; // the core puts everyone in the lever room at the end
			fc.laneYield = (inLobby || inArena) && botevent::orcsgames::mustYield(real > 0, inRound, false);
			const auto d = botevent::decide(botevent::strategyFor(ev, 1), fc);
			actLog(d.act, d.why, fmt::format("feast={} kind={} stage={} real={}", fv.on ? 1 : 0, botevent::feast::kindName(fv.kind), fv.stage, real));
			if (d.act != Act::ATTACK && run.targetId != 0) {
				eventStopAttack(bot, player);
				run.targetId = 0;
			}
			switch (d.act) {
				case Act::RETREAT:
					s_od.fails["low_hp"]++;
					return leave(d.why);
				case Act::LEAVE:
					return leave(d.why);
				case Act::YIELD:
					s_od.laneYields++;
					botlog::debug("[EVENT] lane yield bot='{}' guid={} ev=orcs_feast real='{}' where={} feast={} total={}", bot.name, bot.guid, who, inArena ? "arena" : "lobby",
					                fv.on ? 1 : 0, s_od.laneYields);
					return leave("lane_yield"); // the LEAVE phase walks out of the arena / the lever room
				case Act::ENTER: {
					if (here.z == 7) {
						const int32_t r = stepIn(kOrFeedEntry, "cave_entry");
						if (r > 0 && !kOrCave.contains(toPt(bot.currentPos))) {
							return fail("cave_refused");
						}
						if (r < 0 && run.odStepFails >= 6) {
							return fail("cave_entry_stuck");
						}
						return true;
					}
					if (kOrCave.contains(pos3) && here.z == 11) {
						if (run.odStepFails >= 6) {
							return fail("floor_stuck");
						}
						return changeFloor("feast");
					}
					if (kOrCave.contains(pos3) && here.z == 12) {
						const int32_t r = stepIn(kOrFeast, "feast_tp");
						if (r > 0) {
							run.odWaitMs = now;
							run.odGameStep = 0;
						} else if (r < 0 && run.odStepFails >= 6) {
							return fail("feast_tp_stuck");
						}
						return true;
					}
					approach(kOrFeedOutside, 1);
					return true;
				}
				case Act::ATTACK:
				case Act::PLAY:
					break;
				default:
					return true;
			}
			if (!inArena) {
				// The lever room: the team gathers; the lowest guid pulls once mayPull says so.
				if (run.odWaitMs == 0) {
					run.odWaitMs = now;
				}
				if (fv.on) {
					// someone else's feast (bots: a real one would have made this bot yield): wait it out a little
					if (now - run.odWaitMs > 150000) {
						s_od.feastBusy++;
						return leave("feast_busy");
					}
					return true;
				}
				const auto team = teamIn(kFtLobbyBox, [](const EventRun &r) { return r.odFeasts == 0; });
				const bool lowest = botevent::feast::fetcher(bot.guid, team);
				if (!botevent::feast::mayPull(fv.on, real, static_cast<int32_t>(team.size()), now - run.odWaitMs, lowest)) {
					if (here.z == kFtLever.z && evCheb(here, kFtLever) > 3) {
						approach(kFtLever, 2);
					}
					return now - run.odWaitMs > 240000 ? fail("no_pull") : true;
				}
				if (!nextTo(kFtLever)) {
					approach(kFtLever, 1);
					return true;
				}
				const int64_t festive = odFestive(player);
				useOn(kFtLever, odItemOf(kFtLever, { 8911, 8912 }));
				s_od.feastPulls++;
				run.nextActMs = now + uniform_random(800, 1400);
				if (!kFtArena.contains(toPt(player->getPosition()))) {
					return fail(odFeastCooldown(player) > 0 ? "feast_cooldown" : "lever_refused");
				}
				// the lever took the whole team: count the start once (the puller), each bot its own feast below
				s_od.feastStarts++;
				s_od.laneTakes++;
				botlog::debug("[EVENT] lane take bot='{}' guid={} ev=orcs_feast team={} realNear=0 festive={} total={}", bot.name, bot.guid, team.size(), festive,
				                s_od.laneTakes);
				return true;
			}
			// In the arena with a feast on: the stage's work (orcsoberfest_feast.lua STAGES).
			if (run.odFeasts == 0) {
				run.odFeasts = 1;
				run.odRoundMs = now;
				run.odGameFestive = odFestive(player);
			}
			run.odHammerRound = fv.stage; // the last stage this bot saw (the feast end line)
			auto team = teamIn(kFtArena, [](const EventRun &r) { return r.odFeasts > 0; });
			std::sort(team.begin(), team.end());
			const bool lead = botevent::feast::fetcher(bot.guid, team);
			const size_t rank = static_cast<size_t>(std::find(team.begin(), team.end(), bot.guid) - team.begin());
			// Each bot's own table (rank order: north, west, east, south, the wood corner), next to it on the arena side.
			static const std::array<Position, 5> kStations { Position(33799, 31105, 10), Position(33792, 31112, 10), Position(33807, 31111, 10),
				                                              Position(33798, 31120, 10), Position(33806, 31119, 10) };
			const Position station = kStations[std::min<size_t>(rank, kStations.size() - 1)];
			// The arena's static walkable tiles, the exit teleport and the furniture left out (built once: the feast
			// script furnishes the room at island load). Every walk in the arena goes through it: the stock goTo's A* is
			// free to cross the exit teleport (a1-a4 / the first debug run: dodging bots stepped on it and left the feast).
			static botevent::feast::Grid s_grid;
			static std::vector<Position> s_traps;
			if (s_grid.cell.empty() || now - s_od.feastGridMs > 60000) {
				s_od.feastGridMs = now;
				s_grid = {};
				s_grid.x0 = kFtArena.x0;
				s_grid.y0 = kFtArena.y0;
				s_grid.w = kFtArena.x1 - kFtArena.x0 + 1;
				s_grid.h = kFtArena.y1 - kFtArena.y0 + 1;
				s_grid.z = 10;
				s_grid.cell.assign(static_cast<size_t>(s_grid.w * s_grid.h), 0);
				s_traps.clear();
				for (int32_t x = kFtArena.x0; x <= kFtArena.x1; ++x) {
					for (int32_t y = kFtArena.y0; y <= kFtArena.y1; ++y) {
						const Position p(static_cast<uint16_t>(x), static_cast<uint16_t>(y), 10);
						const auto tile = g_game().map.getTile(p);
						if (!tile || !tile->getGround() || tile->hasProperty(CONST_PROP_BLOCKSOLID) || tile->hasFlag(TILESTATE_TELEPORT) || tile->hasFlag(TILESTATE_FLOORCHANGE)
						    || p == kFtArenaExit) {
							continue;
						}
						s_grid.cell[s_grid.idx(x, y)] = 1;
						if (tileHasItemId(p, kFtTrap) || tileHasItemId(p, kFtTrapArmed) || tileHasItemId(p, kFtTrapSprung)) {
							s_traps.push_back(p);
						}
					}
				}
			}
			const auto &grid = s_grid;
			// One step of a walk inside the arena: the kernel's pick among here and the 8 neighbours (never next to a
			// chaser when another tile is open, orthogonal before diagonal), queued straight to the server. Returns the
			// tile chosen (here = stays).
			// A walk of several steps that starts at once: Creature::startAutoWalk waits a whole step (3 after a diagonal)
			// before the first of a list longer than one, but takes a single step right away and keeps walking while the
			// list has more; so one step is started and the rest put behind it (debug trace: one step a decision, ~0.55 s,
			// slower than the elementals; every decision "walk=0").
			auto walkNow = [&](const std::vector<Direction> &dirs) {
				player->startAutoWalk({ dirs.front() });
				if (!player->listWalkDir.empty() && dirs.size() > 1) {
					player->listWalkDir.assign(dirs.rbegin(), dirs.rend()); // the next step is taken from the back
				}
				run.odKiteSteps += static_cast<int32_t>(dirs.size());
			};
			auto arenaStep = [&](const Position &goal, const std::vector<botevent::Pt> &threats, int32_t want) -> Position {
				std::vector<botevent::Pt> blocked;
				for (const auto &cr : creaturesIn(kFtArena, [&](const std::shared_ptr<Creature> &c) { return c != player; })) {
					blocked.push_back(toPt(cr->getPosition()));
				}
				for (const auto &t : s_traps) {
					if (tileHasItemId(t, kFtTrapArmed)) {
						blocked.push_back(toPt(t)); // stepping on an armed trap disarms it
					}
				}
				const auto fld = botevent::feast::field(grid, toPt(goal));
				const botevent::Pt next = botevent::feast::kiteStep(grid, pos3, threats, blocked, fld, want);
				const Position np(static_cast<uint16_t>(next.x), static_cast<uint16_t>(next.y), here.z);
				if (s_od.feastTrace) {
					std::string th;
					for (const auto &t : threats) {
						th += fmt::format(" {},{}", t.x - kFtArena.x0, t.y - kFtArena.y0);
					}
					botlog::debug("[EVENT] feast trace bot='{}' at={},{} next={},{} goal={},{} want={} reach={} walk={} myMs={} th=[{}]", bot.name, here.x - kFtArena.x0,
					                here.y - kFtArena.y0, next.x - kFtArena.x0, next.y - kFtArena.y0, goal.x - kFtArena.x0, goal.y - kFtArena.y0, want,
					                botevent::feast::reachOf(threats, pos3), player->listWalkDir.size(), player->getStepDuration(DIRECTION_NORTH), th);
				}
				if (np == here) {
					if (!player->listWalkDir.empty()) {
						player->listWalkDir.clear();
						player->stopEventWalk();
					}
					return here;
				}
				// No chaser in the room (stew): the whole way down the field at once; else one step a decision.
				std::vector<Direction> dirs { getDirectionTo(here, np, false) };
				if (threats.empty()) {
					botevent::Pt cur = next;
					for (int32_t i = 0; i < 30 && grid.in(cur.x, cur.y) && fld[grid.idx(cur.x, cur.y)] > 0; ++i) {
						const int32_t fc = fld[grid.idx(cur.x, cur.y)];
						botevent::Pt nb = cur;
						for (int32_t dx = -1; dx <= 1; ++dx) {
							for (int32_t dy = -1; dy <= 1; ++dy) {
								const int32_t nx = cur.x + dx, ny = cur.y + dy;
								if ((dx == 0 && dy == 0) || !grid.walk(nx, ny)) {
									continue;
								}
								const int32_t c = fld[grid.idx(nx, ny)] + (dx != 0 && dy != 0 ? botevent::feast::DIAG_COST : 1);
								if (c == fc && fld[grid.idx(nx, ny)] < fld[grid.idx(nb.x, nb.y)]) {
									nb = { nx, ny, cur.z };
								}
							}
						}
						if (nb.x == cur.x && nb.y == cur.y) {
							break;
						}
						dirs.push_back(getDirectionTo(Position(static_cast<uint16_t>(cur.x), static_cast<uint16_t>(cur.y), here.z),
						                              Position(static_cast<uint16_t>(nb.x), static_cast<uint16_t>(nb.y), here.z), false));
						cur = nb;
					}
					if (!player->listWalkDir.empty()) {
						return np; // a walk down the field is under way: the next decision after it
					}
					walkNow(dirs);
					return np;
				}
				// Chasers near: the next ~0.7 s of steps (the engine decides again in ~0.5 s and replaces them), the
				// chasers moved on by their own step time as the steps go.
				const int32_t myMs = std::max<int32_t>(50, player->getStepDuration(DIRECTION_NORTH));
				int32_t theirMs = 0;
				for (const auto &cr : creaturesIn(kFtArena, [](const std::shared_ptr<Creature> &c) { return c->getMonster() != nullptr && c->getSpeed() > 0; })) {
					const int32_t d = cr->getStepDuration(DIRECTION_NORTH);
					theirMs = theirMs == 0 ? d : std::min(theirMs, d);
				}
				const int32_t steps = std::clamp(1000 / myMs + 1, 3, 6); // past the longest decision gap (~0.6 s)
				const auto path = botevent::feast::kitePath(grid, pos3, threats, blocked, fld, want, steps, myMs, theirMs);
				dirs.clear();
				botevent::Pt cur = pos3;
				for (const auto &q : path) {
					dirs.push_back(getDirectionTo(Position(static_cast<uint16_t>(cur.x), static_cast<uint16_t>(cur.y), here.z),
					                              Position(static_cast<uint16_t>(q.x), static_cast<uint16_t>(q.y), here.z), false));
					cur = q;
				}
				if (dirs.empty()) {
					return here;
				}
				// A queued walk whose next step is the plan's first is left alone: a restarted walk waits a whole step
				// before its first one (Creature::startAutoWalk with more than one step), so replacing it every decision
				// froze the bot (debug trace: 30 decisions on one tile with 3 steps queued while three elementals closed in).
				// A walk under way takes the new plan in place: its step event goes on at the step's own time (stopping
				// and restarting it lost up to a decision gap, ~0.6 s, whenever the old plan ran out first: debug trace,
				// a hasted bot at 250 ms a step covered a tile every ~340 ms, the elementals' own pace).
				if (!player->listWalkDir.empty() && player->eventWalk != 0) {
					player->listWalkDir.assign(dirs.rbegin(), dirs.rend());
					run.odKiteSteps += static_cast<int32_t>(dirs.size());
					return np;
				}
				walkNow(dirs);
				return np;
			};
			if (fv.kind == botevent::feast::Kind::STEW) {
				std::shared_ptr<Item> held;
				for (uint16_t id = 31964; id <= 32002 && !held; id += 2) {
					held = g_game().findItemOfType(player, id, true, -1);
				}
				if (held && held->getID() != fv.wish) {
					// a wish that changed while the bot carried its ingredient: put it down (the cauldron would cost 30 s)
					const auto tile = g_game().map.getTile(here);
					if (tile && held->getParent()) {
						g_game().internalMoveItem(held->getParent(), tile, INDEX_WHEREEVER, held, 1, nullptr, 0, player);
					}
					s_od.stewWrong++;
					return true;
				}
				if (held) {
					// next to the 2x2 cauldron (any of its four tiles), then the ingredient into it
					Position cp = kFtCauldron;
					for (int32_t i = 0; i < 4; ++i) {
						const Position q(static_cast<uint16_t>(kFtCauldron.x + i % 2), static_cast<uint16_t>(kFtCauldron.y + i / 2), kFtCauldron.z);
						if (evCheb(q, here) < evCheb(cp, here)) {
							cp = q;
						}
					}
					if (!nextTo(cp)) {
						arenaStep(cp, {}, 0);
						return true;
					}
					useWith(held, cp, nullptr, nullptr); // the core checks the cauldron by position (isCauldronPos)
					s_od.stewRight++;
					run.nextActMs = now + uniform_random(600, 1200);
					return true;
				}
				// the bot whose table is nearest the wished heap fetches it (the stations of the team's ranks)
				const std::vector<botevent::Pt> stations = [&]() {
					std::vector<botevent::Pt> v;
					for (size_t i = 0; i < std::max<size_t>(1, std::min(team.size(), kStations.size())); ++i) {
						v.push_back(toPt(kStations[i]));
					}
					return v;
				}();
				const bool fetcher = fv.pile.x != 0 && botevent::feast::fetcherRank(stations, toPt(fv.pile)) == std::min(rank, stations.size() - 1);
				if (fetcher && fv.wish != 0 && fv.pile.x != 0) {
					if (!nextTo(fv.pile)) {
						arenaStep(fv.pile, {}, 0);
						return true;
					}
					useOn(fv.pile, odItemOf(fv.pile, { static_cast<uint16_t>(fv.wish - 1) }));
					s_od.stewFetch++;
					run.nextActMs = now + uniform_random(250, 500); // off to the cauldron (debug: take -> add 3.7 s of a 7.4 s wish)
					return true;
				}
				if (here != station && evCheb(here, station) > 0) {
					arenaStep(station, {}, 0); // the others wait at their own tables
				}
				return true;
			}
			// The chasers' stages: every move is a kernel step (feast::kiteStep) that never ends next to an elemental /
			// the angry king while another tile is open; a haste once a chaser is near (what players do).
			auto hasteIfNear = [&](const std::vector<botevent::Pt> &threats) {
				// hasted before they close in (the elementals spawn 4+ off a player)
				if (botevent::feast::reachOf(threats, pos3) <= 8 && !player->hasCondition(CONDITION_HASTE) && pvpCastBestHaste(bot, player)) {
					s_od.feastHastes++;
				}
			};
			auto kiteLog = [&](const char* mode, const std::vector<botevent::Pt> &threats, const Position &goal) {
				if (now - run.odKiteLogMs >= 10000) {
					run.odKiteLogMs = now;
					botlog::debug("[EVENT] feast kite bot='{}' guid={} stage={} mode={} reach={} goal=({},{}) trap=({},{}) beer=({},{}) steps={} lures={} rank={}/{} at=({},{})",
					                bot.name, bot.guid, fv.stage, mode, botevent::feast::reachOf(threats, pos3), goal.x, goal.y, run.odTrap.x, run.odTrap.y, run.odHerdBeer.x,
					                run.odHerdBeer.y, run.odKiteSteps, run.odLures, rank, team.size(), here.x, here.y);
				}
			};
			if (fv.kind == botevent::feast::Kind::BEER) {
				run.nextActMs = now + 100; // a chaser closes a tile every ~0.5 s: decide every 100 ms
				const auto els = creaturesIn(kFtArena, named("rampaging beer elemental"));
				const auto captured = creaturesIn(kFtArena, named("captured beer"));
				std::vector<botevent::Pt> threats;
				for (const auto &c : els) {
					threats.push_back(toPt(c->getPosition()));
				}
				hasteIfNear(threats);
				// herd: the lowest guid drives the captured beers (they run from players) to the north-west casks from
				// their far side; a lone bot herds once no elemental is left or between lures
				// Once no elemental is left, one herder a captured beer (by rank, the beers by creature id): three bots on
				// one beer pushed it into a corner from every side (debug trace: 4 minutes on the last beer).
				std::shared_ptr<Creature> cb;
				if (els.empty()) {
					auto byId = captured;
					std::sort(byId.begin(), byId.end(), [](const auto &a, const auto &b) { return a->getID() < b->getID(); });
					if (static_cast<size_t>(rank) < byId.size()) {
						cb = byId[static_cast<size_t>(rank)];
					}
				} else if (rank == 0 && botevent::feast::reachOf(threats, pos3) > 3) {
					// herding with an elemental on the herder's heels cost a hit every 2 s (debug: all of a lvl-84 herder's
					// 7 hits in herd mode): a chased herder lures its chaser onto a trap first
					cb = nearestOf(captured);
				}
				if (cb) {
					static std::vector<int32_t> s_toCasks;
					if (s_toCasks.size() != grid.cell.size()) {
						s_toCasks = botevent::feast::field(grid, toPt(kFtCasksMid)); // the arena floor does not change
					}
					// a beer that comes no nearer the casks for 3 s with the herder by it: that spot does not move it, the next
					// best one (debug: a beer by the cauldron stood 3 min under one spot; the flee model is a guess). Progress
					// is the beer's casks-field value, not its position: a beer stepping back and forth in the south-east nook
					// by the exit never "stood" and was herded from one spot for 4 min (arm b8).
					const Position bp = cb->getPosition();
					const int32_t bv = grid.in(bp.x, bp.y) ? s_toCasks[grid.idx(bp.x, bp.y)] : INT32_MAX;
					run.odHerdBeer = bp;
					if (cb->getID() != run.odHerdId || bv < run.odHerdBest) {
						run.odHerdId = cb->getID();
						run.odHerdBest = bv;
						run.odHerdMs = now;
						run.odHerdBad.clear();
					} else if (now - run.odHerdMs > 3000 && evCheb(here, bp) <= 2) {
						run.odHerdBad.push_back(here);
						run.odHerdMs = now;
						s_od.herdStuck++;
						botlog::debug("[EVENT] feast herd stuck bot='{}' guid={} beer=({},{}) spot=({},{}) tried={}", bot.name, bot.guid, bp.x, bp.y, here.x, here.y,
						                run.odHerdBad.size());
						if (run.odHerdBad.size() > 12) {
							run.odHerdBad.clear(); // every spot tried: round again
						}
					}
					std::vector<botevent::Pt> bad;
					for (const auto &b : run.odHerdBad) {
						bad.push_back(toPt(b));
					}
					botevent::Pt hs = botevent::feast::herdSpotGrad(grid, toPt(bp), s_toCasks, bad);
					if (hs.x == 0) {
						hs = botevent::feast::herdSpotFlee(grid, toPt(bp), s_toCasks, pos3, bad);
					}
					if (hs.x == 0) {
						hs = botevent::feast::herdSpot(grid, toPt(cb->getPosition()), toPt(kFtCasksMid), pos3);
					}
					const Position goal = toPos(hs);
					arenaStep(goal, threats, 2);
					s_od.herdSteps++;
					kiteLog("herd", threats, goal);
					return true;
				}
				// a captured beer runs from the player nearest it: the others keep farther off than the herder, or they
				// drive it away from the casks
				for (const auto &c : captured) {
					threats.push_back(toPt(c->getPosition()));
				}
				if (els.empty()) {
					// out of the beers' way and off their way in: far from every captured beer and from the casks (a beer
					// runs from the nearest player: bots waiting at the north table turned the last beer back from the
					// casks again and again, arm b3: 107 s for it)
					Position spot = station;
					int32_t farthest = -1;
					for (const auto &st : kStations) {
						int32_t d = INT32_MAX;
						for (const auto &c : captured) {
							d = std::min<int32_t>(d, std::max(std::abs(st.x - c->getPosition().x), std::abs(st.y - c->getPosition().y)));
						}
						d += 2 * std::max(std::abs(st.x - kFtCasksMid.x), std::abs(st.y - kFtCasksMid.y));
						if (d > farthest) {
							farthest = d;
							spot = st;
						}
					}
					if (here != spot) {
						arenaStep(spot, threats, 3);
					}
					kiteLog("clear", threats, spot);
					return true;
				}
				// A bot no faster than the elementals cannot shake one off (debug: a level-84 knight, 6 hits in the first
				// 7 s of a beer stage): it keeps away at the station farthest from them while a faster mate works the traps.
				{
					int32_t theirMs = 0;
					for (const auto &c : els) {
						const int32_t d = c->getStepDuration(DIRECTION_NORTH);
						theirMs = theirMs == 0 ? d : std::min(theirMs, d);
					}
					const auto fast = [&](const std::shared_ptr<Player> &p) {
						return theirMs > 0 && p->getStepDuration(DIRECTION_NORTH) * 10 < theirMs * 9; // 10 % quicker at least
					};
					bool mateFast = false;
					for (const auto g : team) {
						const auto mate = g != bot.guid ? g_game().getPlayerByGUID(g) : nullptr;
						mateFast = mateFast || (mate && kFtArena.contains(toPt(mate->getPosition())) && fast(mate));
					}
					if (theirMs > 0 && !fast(player) && mateFast) {
						Position spot = station;
						int32_t farthest = -1;
						for (const auto &st : kStations) {
							int32_t d = INT32_MAX;
							for (const auto &c : els) {
								d = std::min<int32_t>(d, std::max(std::abs(st.x - c->getPosition().x), std::abs(st.y - c->getPosition().y)));
							}
							if (d > farthest) {
								farthest = d;
								spot = st;
							}
						}
						run.odTrap = {};
						arenaStep(spot, threats, 3);
						s_od.slowKeeps++;
						kiteLog("slow", threats, spot);
						return true;
					}
				}
				// Two or more elementals within 4: no trap work, out onto the open floor first (the room's middle, south
				// of the cauldron), 3 off them; one chaser at a time is lured (arm b6: a bot luring by the north wall with
				// two on it was boxed in, 15 hits in 14 s).
				{
					int32_t closeBy = 0;
					for (const auto &c : els) {
						closeBy += botevent::feast::reach(toPt(c->getPosition()), pos3) <= 4 ? 1 : 0;
					}
					if (closeBy >= 2) {
						// #feast-wins: the deepest open tile of the bot's own escape region (feast::safeGoal), else the room's middle
						static const Position kOpen(33802, 31115, 10);
						int32_t elMs = 0;
						for (const auto &c : els) {
							const int32_t d = c->getStepDuration(DIRECTION_NORTH);
							elMs = elMs == 0 ? d : std::min(elMs, d);
						}
						const botevent::Pt sgp = botevent::feast::safeGoal(grid, pos3, threats, std::max<int32_t>(50, player->getStepDuration(DIRECTION_NORTH)),
						                                                  std::max<int32_t>(50, elMs));
						const Position openGoal = (sgp.x == pos3.x && sgp.y == pos3.y) ? kOpen : Position(static_cast<uint16_t>(sgp.x), static_cast<uint16_t>(sgp.y), here.z);
						arenaStep(openGoal, threats, 3);
						s_od.openRuns++;
						kiteLog("open", threats, openGoal);
						return true;
					}
				}
				// the trap this bot works with: kept while it is a trap no chaser stands next to, else the cheapest
				std::vector<botevent::feast::Trap> traps;
				int32_t mine = -1;
				for (const auto &t : s_traps) {
					botevent::feast::Trap tr;
					tr.at = toPt(t);
					tr.armed = tileHasItemId(t, kFtTrapArmed);
					const bool usable = tr.armed || tileHasItemId(t, kFtTrap);
					for (const auto &[g, r] : eventRuns_) {
						if (g != bot.guid && r.ev == ev && r.odTrap == t) {
							tr.taken = true;
						}
					}
					if (!usable) {
						tr.taken = true; // sprung: back to an empty trap in 2 s
					}
					if (t == run.odTrap && usable && !tr.taken) {
						mine = static_cast<int32_t>(traps.size());
					}
					traps.push_back(tr);
				}
				if (mine < 0 || (!traps[static_cast<size_t>(mine)].armed && botevent::feast::reachOf(threats, traps[static_cast<size_t>(mine)].at) < 2)) {
					mine = botevent::feast::pickTrap(grid, traps, botevent::feast::field(grid, pos3), threats);
					run.odTrap = mine >= 0 ? toPos(traps[static_cast<size_t>(mine)].at) : Position {};
				}
				if (mine < 0) {
					// no trap to work with: keep away from them, near the own table
					arenaStep(station, threats, 2);
					kiteLog("keep", threats, station);
					return true;
				}
				const auto &trap = traps[static_cast<size_t>(mine)];
				const Position trapPos = toPos(trap.at);
				if (!trap.armed) {
					// arming stands the bot still a moment: only with every elemental 2+ steps off (arm b4: armed at
					// reach 1, two elementals closed in, 2 hits on one tick)
					if (nextTo(trapPos) && botevent::feast::reachOf(threats, pos3) >= 2) {
						useOn(trapPos, odItemOf(trapPos, { kFtTrap }));
						s_od.trapsArmed++;
						run.nextActMs = now + uniform_random(150, 300);
						return true;
					}
					arenaStep(trapPos, threats, 2);
					kiteLog("arm", threats, trapPos);
					return true;
				}
				// armed: stand beyond it on the line of the elemental nearest it, so that one walks over it
				std::shared_ptr<Creature> chaser;
				int32_t bestR = INT32_MAX;
				for (const auto &c : els) {
					const int32_t r = botevent::feast::reach(toPt(c->getPosition()), pos3);
					if (r < bestR) {
						bestR = r;
						chaser = c;
					}
				}
				const botevent::Pt spot = chaser ? botevent::feast::lureSpot(grid, toPt(chaser->getPosition()), trap.at) : botevent::Pt {};
				if (spot.x == 0) {
					run.odTrap = {};
					arenaStep(station, threats, 2);
					return true;
				}
				const Position lure = toPos(spot);
				if (here == lure) {
					run.odLures++;
					s_od.lureWaits++;
				}
				// 2 off the chasers even on the lure spot: the bot gives way along the line and the chaser walks over the
				// trap after it (waiting at reach 1 cost hits: debug, a second elemental closed in; arm b1, a lvl-1397 bot
				// hit 3 times in 4 s on a spot 1 beyond the trap)
				arenaStep(lure, threats, 2);
				kiteLog("lure", threats, lure);
				return true;
			}
			if (fv.kind == botevent::feast::Kind::CHUCK) {
				run.nextActMs = now + 100;
				const auto king = nearestOf(creaturesIn(kFtArena, named("angry king chuck")));
				const auto beer = nearestOf(creaturesIn(kFtArena, named("strong orger beer")));
				std::vector<botevent::Pt> threats;
				if (king) {
					threats.push_back(toPt(king->getPosition()));
				}
				hasteIfNear(threats);
				// the barrel sits in the south-west corner: only while the king is not near (debug: the lead waiting by it
				// was the king's nearest player, cornered there and thrown out after 3 hits in 16 s)
				if (!beer && lead && botevent::feast::reachOf(threats, pos3) >= 3) {
					// the barrel by the cook rolls out the next strong beer
					if (nextTo(kFtBarrel) && botevent::feast::reachOf(threats, pos3) >= 1) {
						useOn(kFtBarrel, odItemOf(kFtBarrel, { 32004 }));
						s_od.barrelUses++;
						run.nextActMs = now + uniform_random(500, 900);
						return true;
					}
					arenaStep(kFtBarrel, threats, 3);
					kiteLog("barrel", threats, kFtBarrel);
					return true;
				}
				// Between beers a baiter (rank 1; alone: the lead) keeps the king on itself 3 off by the cauldron, where the
				// beers roll out, while the lead works the barrel; the rest keep 3 off at the station farthest from him
				// (arm b1: the lead walked barrel -> lure -> barrel, 4-19 s a drink, chuck 79 s).
				const bool baiter = rank == std::min<size_t>(1, team.size() - 1);
				// with a beer out, the bot the king walks to (the nearest; arm b2: he kept after the lead while the
				// lurer waited on its spot, 81 s for one drink) stands beyond it
				bool chased = true;
				if (king) {
					const Position kp = king->getPosition();
					const int32_t mineD = std::max(std::abs(here.x - kp.x), std::abs(here.y - kp.y));
					for (const auto g : team) {
						const auto mate = g != bot.guid ? g_game().getPlayerByGUID(g) : nullptr;
						if (mate && kFtArena.contains(toPt(mate->getPosition()))) {
							const Position mp = mate->getPosition();
							const int32_t d = std::max(std::abs(mp.x - kp.x), std::abs(mp.y - kp.y));
							if (d < mineD || (d == mineD && g < bot.guid)) {
								chased = false;
							}
						}
					}
				}
				// a king out of sight forgets his target and stands (arm b5: everybody 12+ off, 2.5 min without a drink):
				// the bot nearest him walks up to 5 off first, then lures
				if (king && chased && evCheb(here, king->getPosition()) > 6) {
					arenaStep(king->getPosition(), threats, 3);
					s_od.kingFetches++;
					kiteLog("fetch", threats, king->getPosition());
					return true;
				}
				if (king && beer && chased) {
					const botevent::Pt spot = botevent::feast::lureSpot(grid, toPt(king->getPosition()), toPt(beer->getPosition()));
					const Position lure = spot.x != 0 ? toPos(spot) : station;
					arenaStep(lure, threats, 3); // 3 off the king: 3 hits throw a player out (arm b4: a lurer at reach 1 was hit 3 times)
					kiteLog("lure", threats, lure);
					return true;
				}
				if (king && !beer && baiter && !lead) {
					arenaStep(kFtCauldron, threats, 3); // the king follows; the next beer rolls out 2-4 tiles from the cauldron
					kiteLog("bait", threats, kFtCauldron);
					return true;
				}
				Position spot = station;
				if (king) {
					int32_t farthest = -1;
					for (const auto &st : kStations) {
						const int32_t d = std::max(std::abs(st.x - king->getPosition().x), std::abs(st.y - king->getPosition().y));
						if (d > farthest) {
							farthest = d;
							spot = st;
						}
					}
				}
				if (here != spot) {
					arenaStep(spot, threats, 3);
				}
				kiteLog("clear", threats, spot);
				return true;
			}
			if (fv.kind == botevent::feast::Kind::TREASURE) {
				const auto chest = nearestOf(creaturesIn(kFtArena, named("orger treasure")));
				if (chest) {
					if (run.targetId != chest->getID()) {
						s_od.treasureHits++;
					}
					s_ev.mwcTarget[bot.guid] = chest->getName();
					eventAttack(bot, run, player, chest);
				}
				return true;
			}
			return true;
		}

		// ======================================== Rise of Devovorga: the girl, the lair ========================================
		const bool inChamber = kDvChamberBox.contains(pos3);
		const bool onAbove = here.z == kDvAbove.z && evCheb(here, kDvAbove) <= 14;
		botevent::Ctx dc;
		dc.active = eventRunActive(run);
		dc.hpPct = hpPct;
		dc.retreatHpPct = retreat;
		dc.performLeftMs = run.performUntilMs - now;
		dc.atWork = inChamber;
		std::shared_ptr<Creature> girl, foe;
		botevent::devo::LairFoe foeKind = botevent::devo::LairFoe::NONE;
		botevent::devo::LairRule foeRule;
		std::vector<Position> blooms;
		const bool ranged = (static_cast<uint8_t>(huntVocBit(getBaseVocation(bot.vocationId))) & (1 | 2 | 4)) != 0;
		auto nextToBloom = [&](const Position &p) {
			for (const auto &b : blooms) {
				if (b.z == p.z && evCheb(b, p) <= 1) {
					return true;
				}
			}
			return false;
		};
		if (ev == EventId::DEVO_GIRL) {
			for (const auto &n : Spectators().find<Npc>(kDvGirl, false, 10, 10, 10, 10)) {
				if (n && lower(n->getName()) == "a beautiful girl") {
					girl = n;
				}
			}
			dc.npcNear = girl && girl->getPosition().z == here.z && evCheb(girl->getPosition(), here) <= 3;
			dc.talking = run.talkStep != 0;
			dc.workDone = run.odGreeted;
		} else if (inChamber) {
			// the lair's foes and the blooms' tiles (nobody stands next to a bloom: its melee hits 9600-9900)
			const auto all = creaturesIn(kDvChamberBox, [](const std::shared_ptr<Creature> &x) { return x->getMonster() != nullptr; });
			for (const auto &m : all) {
				if (botevent::devo::lairFoe(lower(m->getName())) == botevent::devo::LairFoe::BLOOM) {
					blooms.push_back(m->getPosition());
				}
			}
			int32_t bestRank = 0, bestD = INT32_MAX;
			for (const auto &m : all) {
				const auto kind = botevent::devo::lairFoe(lower(m->getName()));
				bool nearBloom = false;
				for (const auto &b : blooms) {
					nearBloom = nearBloom || (b != m->getPosition() && evCheb(b, m->getPosition()) <= 2);
				}
				const auto rule = botevent::devo::lairRule(kind, ranged, static_cast<int32_t>(player->getMaxHealth()), nearBloom);
				if (!rule.may) {
					continue;
				}
				const int32_t rank = botevent::devo::lairFoeRank(kind), dd = evCheb(m->getPosition(), here);
				if (rank > bestRank || (rank == bestRank && dd < bestD)) {
					bestRank = rank;
					bestD = dd;
					foe = m;
					foeKind = kind;
					foeRule = rule;
				}
			}
			// the one being fought keeps priority while it is still a fair target
			if (target && targetAlive && foe && target != foe && kDvChamberBox.contains(toPt(target->getPosition()))) {
				const auto tk = botevent::devo::lairFoe(lower(target->getName()));
				if (botevent::devo::lairFoeRank(tk) >= bestRank) {
					foe = target;
					foeKind = tk;
					foeRule = botevent::devo::lairRule(tk, ranged, static_cast<int32_t>(player->getMaxHealth()), false);
				}
			}
			dc.targetInView = foe != nullptr;
		}
		const auto d = botevent::decide(botevent::strategyFor(ev, 1), dc);
		actLog(d.act, d.why, fmt::format("stage={} sub='{}' wakes={} foe={} chamber={}", s_od.dvStage, s_od.dvSub, s_od.dvWakes, botevent::devo::lairFoeName(foeKind), inChamber ? 1 : 0));
		if (d.act != Act::ATTACK && run.targetId != 0) {
			eventStopAttack(bot, player);
			run.targetId = 0;
		}
		// Next to a Bloom of Doom (speed 0, melee only): one step out of its reach first, whatever comes next.
		if (inChamber && d.act != Act::RETREAT && d.act != Act::LEAVE && nextToBloom(here)) {
			for (const auto &b : blooms) {
				if (b.z == here.z && evCheb(b, here) <= 1) {
					const Position away = toPos(botevent::devo::standOff(toPt(b), pos3, 3));
					if (!player->listWalkDir.empty()) {
						player->listWalkDir.clear();
						player->stopEventWalk();
					}
					goTo(bot, away, 0);
					s_od.lairDodges++;
					if (s_od.lairDodges <= 100 || s_od.lairDodges % 50 == 0) {
						botlog::debug("[EVENT] lair dodge bot='{}' guid={} bloom=({},{},{}) at=({},{},{}) to=({},{},{}) total={}", bot.name, bot.guid, b.x, b.y, b.z, here.x, here.y,
						                here.z, away.x, away.y, away.z, s_od.lairDodges);
					}
					break;
				}
			}
		}
		switch (d.act) {
			case Act::RETREAT:
				s_od.fails["low_hp"]++;
				if (ev == EventId::DEVO_LAIR) {
					s_od.lairRetreats++;
				}
				return leave(d.why);
			case Act::LEAVE:
				return leave(d.why);
			case Act::ENTER: {
				if (onAbove) {
					// thrown up to the z9 cave (the blooms are done): back down the hole beside the landing
					Position hole = odHoleNear(kDvHoleGuess, 4);
					if (hole.x == 0) {
						hole = odHoleNear(here, 8);
					}
					if (hole.x == 0) {
						return fail("no_hole");
					}
					const int32_t r = stepIn(hole, "lair_hole");
					if (r > 0 && kDvChamberBox.contains(toPt(bot.currentPos))) {
						s_od.lairHoles++;
					} else if (r < 0 && run.odStepFails >= 6) {
						return fail("hole_stuck");
					}
					return true;
				}
				if (here.z == kDvGate.z && evCheb(here, kDvGate) <= 12) {
					const int32_t r = stepIn(kDvGate, "vengoth_gate");
					if (r > 0 && kDvChamberBox.contains(toPt(bot.currentPos))) {
						s_od.gateSteps++;
						if (ev == EventId::DEVO_LAIR) {
							s_od.lairEnters++;
						}
					} else if (r != 0) {
						s_od.gateFails++;
						if (run.odStepFails >= 4) {
							return fail("gate_refused");
						}
					}
					return true;
				}
				approach(kDvLanding, 1);
				return true;
			}
			case Act::GREET: {
				if (now < run.talkAtMs) {
					return true;
				}
				const auto wakesNow = [&]() -> int32_t {
					const auto w = g_kv().scoped("devovorga")->get("world");
					if (!w || !std::holds_alternative<MapType>(w->getVariant())) {
						return -1;
					}
					const auto &m = std::get<MapType>(w->getVariant());
					const auto it = m.find("wakes");
					return it != m.end() && it->second ? static_cast<int32_t>(std::llround(it->second->getNumber())) : -1;
				};
				if (run.talkStep == 0) {
					if (girl) {
						const auto dir = getDirectionTo(here, girl->getPosition(), false);
						if (player->getDirection() != dir) {
							botTurn(player, dir);
						}
					}
					run.odWakesSeen = wakesNow();
					botSayLocal(player, "hi"); // the greeting: devovorga.lua D.onGirlGreet counts it (60 s apart)
					run.talkStep = 1;
					run.talkAtMs = now + uniform_random(2500, 5000);
					s_od.girlGreets++;
					return true;
				}
				botSayToNpc(player, "bye");
				run.talkStep = 0;
				run.odGreeted = true;
				const int32_t after = wakesNow();
				const bool counted = run.odWakesSeen >= 0 && after > run.odWakesSeen;
				s_od.girlCounted += counted ? 1 : 0;
				botlog::debug("[EVENT] devo girl greet bot='{}' guid={} counted={} wakes={}->{} stage={} total={}/{}", bot.name, bot.guid, counted ? 1 : 0,
				                run.odWakesSeen, after, s_od.dvStage, s_od.girlCounted, s_od.girlGreets);
				return true;
			}
			case Act::SEARCH:
				approach(girl ? girl->getPosition() : kDvGirl, 2);
				return true;
			case Act::ATTACK: {
				if (!foe) {
					return true;
				}
				s_ev.mwcTarget[bot.guid] = foe->getName();
				const int32_t dd = evCheb(foe->getPosition(), here);
				if (ranged) {
					// ranged: no chase in the lair (a chase walked a sorcerer next to a bloom: dead in 22 s); spells from where it
					// stands, Devovorga from just outside her radius-6 hit, a walk closer only to a tile no bloom reaches
					if (run.targetId != foe->getID()) {
						run.targetId = foe->getID();
						run.engaged = true;
						botlog::debug("[EVENT] attack bot='{}' guid={} ev={} target='{}' id={} dist={} standoff={}", bot.name, bot.guid, evn, foe->getName(), run.targetId, dd,
						                foeRule.minDist);
					}
					bot.huntTargetId = run.targetId;
					if (player->getAttackedCreature() != foe) {
						player->setAttackedCreature(foe);
					}
					if (player->getFollowCreature()) {
						player->setFollowCreature(nullptr);
					}
					castSpell(bot, foe);
				} else {
					eventAttack(bot, run, player, foe);
				}
				if (ranged && player->listWalkDir.empty()) {
					const int32_t want = std::max<int32_t>(foeRule.minDist, foeKind == botevent::devo::LairFoe::DEVOVORGA ? foeRule.minDist : 4);
					if (dd < foeRule.minDist || dd > want + 2) {
						const Position stand = toPos(botevent::devo::standOff(toPt(foe->getPosition()), pos3, want));
						if (!nextToBloom(stand)) {
							goTo(bot, stand, 0);
						}
					}
				}
				return true;
			}
			case Act::PATROL:
				if (inChamber && (here.z != kDvChamber.z || evCheb(here, kDvChamber) > 2)) {
					approach(kDvChamber, 2);
				}
				return true;
			default:
				return true;
		}
	}

	botevent::Ctx c;
	c.active = eventRunActive(run);
	c.stage = 1;
	c.hpPct = hpPct;
	c.retreatHpPct = retreat;
	c.performLeftMs = run.performUntilMs - now;
	std::shared_ptr<Creature> prey;
	std::shared_ptr<Creature> boss;
	if (ev == EventId::ORCS_ISLAND) {
		prey = pickTarget([](const std::shared_ptr<Creature> &m) { return kOrIsland.contains(toPt(m->getPosition())) && botevent::orcs::isIslandPrey(lower(m->getName())); });
	} else if (ev == EventId::DEVO_INCARNATION) {
		const auto &inc = kDevoInc[std::min<size_t>(run.site, 4)];
		const std::string bn = botevent::devo::INC[std::min<size_t>(run.site, 4)].boss;
		prey = pickTarget([&](const std::shared_ptr<Creature> &m) { return inc.site.region.contains(toPt(m->getPosition())) && lower(m->getName()) == bn; });
	} else if (ev == EventId::ORCS_SCHNITZEL) {
		// Schnitzel Points as the core has them: every 5 s, at once after a grind.
		if (run.odPoints < 0 || now - run.odReadMs > 5000) {
			run.odPoints = odPoints(player);
			run.odReadMs = now;
		}
		c.pointsFull = run.odPoints >= botevent::orcs::MAX_POINTS;
		c.grinderHeld = player->getItemTypeCount(kOrGrinder) > 0;
		for (const auto &m : Spectators().find<Monster>(here, false, 7, 7, 5, 5)) {
			if (m && !m->isRemoved() && m->getPosition().z == here.z && lower(m->getName()) == "the great schnitzel") {
				boss = m;
			}
		}
		c.bossInView = boss != nullptr;
		c.grinderKnown = !c.grinderHeld && !run.odNoRoom && findItem(isGrinderId, 7, kOrLair).x != 0;
		prey = pickTarget([](const std::shared_ptr<Creature> &m) { return kOrLair.contains(toPt(m->getPosition())) && lower(m->getName()) == "spawn of the schnitzel"; });
	} else if (ev == EventId::ORCS_FEEDING) {
		c.foodHeld = 0;
		for (uint16_t id = 32026; id <= 32031; ++id) {
			c.foodHeld += static_cast<int32_t>(player->getItemTypeCount(id));
		}
		if (c.foodHeld == 0) {
			run.odFoodSinceMs = 0;
		}
		const bool porker = tileItemIf(kOrPorker, isPorkerId) != nullptr;
		const bool cooldown = std::llround(odKv(player, "orcsoberfest", "porker", "cooldown")) > static_cast<int64_t>(std::time(nullptr));
		c.feedable = porker && !cooldown;
		c.feedDue = botevent::orcs::feedDue(c.foodHeld, run.odFoodSinceMs ? now - run.odFoodSinceMs : 0, c.performLeftMs);
		c.atWork = inCave;
		c.foodKnown = inCave && !run.odNoRoom && findItem(isFoodId, 6, kOrCave).x != 0;
		if (inCave) {
			prey = pickTarget([](const std::shared_ptr<Creature> &m) { return kOrCave.contains(toPt(m->getPosition())) && botevent::orcs::isOrger(lower(m->getName())); });
		} else if (onIsland && run.odFeeds > 0) {
			// The slaughter: who fed the porker may hit the Fat Porker (it never attacks back).
			prey = pickTarget([](const std::shared_ptr<Creature> &m) { return lower(m->getName()) == "fat porker"; });
			if (prey) {
				s_od.fatHits++;
			}
		}
	} else if (ev == EventId::DEVO_REWARD) {
		if (now - run.odReadMs > 3000) {
			run.odEligible = odDevoEligible(player);
			run.odClaimed = odStatueClaimed(player);
			run.odChestMask = odChestMask(player);
			run.odReadMs = now;
		}
		// #68 routes: every chest of the rooms the bot's level opens (A -> Bn -> Bs -> C), not only the statue.
		const int32_t next = botevent::devo::nextChest(static_cast<int32_t>(player->getLevel()), run.odChestMask, run.odChestTry, devoRoomOf(here));
		c.chestDue = run.odEligible && next >= 0;
		c.workDone = !run.odEligible || next < 0;
	}
	// The Fat Porker is hit while the bot is out of the cave (the strategy's `to_the_cave` would send it back in).
	c.targetInView = prey != nullptr && (ev != EventId::ORCS_FEEDING || inCave);

	const auto d = botevent::decide(botevent::strategyFor(ev, 1), c);
	Act act = d.act;
	const char* why = d.why;
	if (ev == EventId::ORCS_FEEDING && prey && !inCave && (act == Act::ENTER || act == Act::PATROL)) {
		act = Act::ATTACK;
		why = "fat_porker";
	}
	if (run.lastAct != botevent::actName(act)) {
		run.lastAct = botevent::actName(act);
		castLog(bot, fmt::format("EVENT: {} ({})", run.lastAct, why));
		botlog::debug("[EVENT] act bot='{}' guid={} ev={} act={} why={} hp={}% points={} grinder={} food={} cave={} at=({},{},{})", bot.name, bot.guid, evn,
		                run.lastAct, why, hpPct, run.odPoints, c.grinderHeld ? 1 : 0, c.foodHeld, inCave ? 1 : 0, here.x, here.y, here.z);
	}
	if (act != Act::ATTACK && run.targetId != 0) {
		eventStopAttack(bot, player);
		run.targetId = 0;
	}

	switch (act) {
		case Act::LEAVE:
		case Act::RETREAT:
			if (act == Act::RETREAT) {
				s_od.fails["low_hp"]++;
			}
			return leave(why);
		case Act::ATTACK:
			if (prey) {
				s_ev.mwcTarget[bot.guid] = prey->getName();
				eventAttack(bot, run, player, prey);
			}
			return true;
		case Act::GRIND: {
			// The grinder from the backpack used on The Great Schnitzel (the core allows it from any distance in sight).
			const auto grinder = g_game().findItemOfType(player, kOrGrinder, true, -1);
			if (!grinder || !boss) {
				return true;
			}
			Position fromPos;
			uint8_t fromStack = 0;
			g_game().internalGetPosition(grinder, fromPos, fromStack);
			const auto bt = g_game().map.getTile(boss->getPosition());
			const int32_t sp = bt ? bt->getThingIndex(boss) : 0;
			const int32_t before = odPoints(player);
			g_actions().useItemEx(player, fromPos, boss->getPosition(), static_cast<uint8_t>(std::clamp(sp, 0, 255)), grinder, false, boss);
			const int32_t after = odPoints(player);
			run.odPoints = after;
			run.odReadMs = now;
			if (after > before) {
				run.odGrinds++;
				s_od.grinds++;
				run.odUseFails = 0;
			} else {
				s_od.grindFails++;
				if (++run.odUseFails >= 3) {
					return fail("grind_refused");
				}
			}
			botlog::debug("[EVENT] schnitzel grind bot='{}' guid={} town='{}' points={}->{} grinds={} bossHp={}%", bot.name, bot.guid,
			                kOrTowns[std::min<size_t>(run.site, OR_TOWNS - 1)].name, before, after, run.odGrinds,
			                boss->getMaxHealth() > 0 ? static_cast<int64_t>(boss->getHealth()) * 100 / boss->getMaxHealth() : 0);
			run.nextActMs = now + uniform_random(1200, 2200);
			return true;
		}
		case Act::PICKUP:
			pickUp(ev == EventId::ORCS_SCHNITZEL ? isGrinderId : isFoodId, ev == EventId::ORCS_SCHNITZEL ? "grinder" : "food");
			return true;
		case Act::FEED: {
			// Out of the cave first (its exit puts you in front of the entry), then to the sty, then each food item
			// used on the porker from outside the fence.
			if (inCave && here.z == 12) {
				if (run.odStepFails >= 6) {
					return fail("ladder_stuck");
				}
				return changeFloor("feed");
			}
			if (inCave) {
				if (stepOnto(kOrCaveExit, "cave_exit") < 0 && run.odStepFails >= 6) {
					return fail("cave_exit_stuck");
				}
				return true;
			}
			if (here.z != kOrPorkerFront.z || evCheb(here, kOrPorkerFront) > 3) {
				approach(kOrPorkerFront, 2);
				return true;
			}
			const auto porker = tileItemIf(kOrPorker, isPorkerId);
			std::shared_ptr<Item> food;
			for (uint16_t id = 32026; id <= 32031 && !food; ++id) {
				food = g_game().findItemOfType(player, id, true, -1);
			}
			if (!porker || !food) {
				return true;
			}
			Position fromPos;
			uint8_t fromStack = 0;
			g_game().internalGetPosition(food, fromPos, fromStack);
			const auto pt = g_game().map.getTile(kOrPorker);
			const int32_t sp = pt ? pt->getThingIndex(porker) : 0;
			const int32_t before = c.foodHeld;
			g_actions().useItemEx(player, fromPos, kOrPorker, static_cast<uint8_t>(std::clamp(sp, 0, 255)), food, false);
			int32_t after = 0;
			for (uint16_t id = 32026; id <= 32031; ++id) {
				after += static_cast<int32_t>(player->getItemTypeCount(id));
			}
			if (after < before) {
				run.odFeeds++;
				s_od.feeds++;
				run.odUseFails = 0;
			} else {
				s_od.feedFails++;
				if (++run.odUseFails >= 3) {
					return fail("feed_refused");
				}
			}
			botlog::debug("[EVENT] porker feed bot='{}' guid={} ok={} food={}->{} feeds={}", bot.name, bot.guid, after < before ? 1 : 0, before, after, run.odFeeds);
			run.nextActMs = now + uniform_random(900, 1600);
			return true;
		}
		case Act::ENTER: {
			// Into the Feeding Grounds: the teleport north of the arrival; the core charges the 10 points (or lets a
			// bot with access time left in).
			const int32_t r = stepOnto(kOrFeedEntry, "cave_entry");
			if (r > 0) {
				const bool in = kOrCave.contains(toPt(bot.currentPos));
				(in ? s_od.caveEnters : s_od.caveEnterFails)++;
				run.odEnters += in ? 1 : 0;
				if (!in) {
					return fail("cave_refused");
				}
			} else if (r < 0 && run.odStepFails >= 6) {
				s_od.caveEnterFails++;
				return fail("cave_entry_stuck");
			}
			return true;
		}
		case Act::OPEN_CHEST: {
			using namespace botevent::devo;
			const int32_t room = devoRoomOf(here);
			const int32_t ci = nextChest(static_cast<int32_t>(player->getLevel()), run.odChestMask, run.odChestTry, room);
			if (ci < 0) {
				return true; // the context reads it as done next tick
			}
			if (run.odChest != ci) {
				run.odChest = static_cast<int8_t>(ci);
				run.odChestSinceMs = now;
				run.odCrossFails = 0;
			}
			const Position chestPos = kDevoChest[ci];
			const char* key = CHEST[ci].key;
			auto giveUp = [&](const char* why) {
				run.odChestTry[ci] = CHEST_TRIES;
				s_od.chestFails++;
				s_od.chestFailBy[static_cast<size_t>(ci)]++;
				botlog::debug("[EVENT] devo chest bot='{}' guid={} chest={} gaveUp={} at=({},{},{}) room={} lvl={}", bot.name, bot.guid, key, why, here.x, here.y, here.z,
				                room, player->getLevel());
				return true;
			};
			// Not in the chest's room: the next crossing of the chain (devo::nextRoom) first.
			const int32_t want = CHEST[ci].room;
			int32_t onCross = -1;
			for (int32_t k = 0; k < 2; ++k) {
				onCross = here == kDevoCross[k].tile ? k : onCross;
			}
			if (onCross >= 0 || (room != want && room != ROOM_NONE)) {
				if (now - run.odChestSinceMs > 90000 || run.odCrossFails >= 6) {
					return giveUp(onCross >= 0 ? "cross_stuck" : "room_unreachable");
				}
				if (now - run.odStepMs < 1200) {
					return true;
				}
				Position to {};
				const char* what = "";
				int32_t k = -1;
				if (onCross >= 0) {
					// On a destination-less teleport: off it on the side of the room the bot is going to.
					k = onCross;
					to = want > k ? kDevoCross[k].high : kDevoCross[k].low;
					what = "off";
				} else {
					const int32_t nr = nextRoom(room, want);
					if (nr == ROOM_NONE) {
						return giveUp("no_way_back");
					}
					k = std::min(room, nr);
					const auto &cr = kDevoCross[k];
					if (here.z != cr.tile.z || evCheb(here, cr.tile) > 1) {
						approach(nr > room ? cr.low : cr.high, 0);
						return true;
					}
					to = cr.tile;
					what = k == 2 ? "gate" : "on";
				}
				if (!player->listWalkDir.empty()) {
					player->listWalkDir.clear();
					player->stopEventWalk();
				}
				run.odStepMs = now;
				const Position from = bot.currentPos;
				g_game().internalMoveCreature(player, getDirectionTo(from, to, false), FLAG_NOLIMIT);
				const Position landed = player->getPosition();
				// the gate's scripted move puts the bot in room C (devovorga.lua rewardInner); a teleport tile with no
				// destination leaves it standing on the tile
				const bool ok = k == 2 ? devoRoomOf(landed) == ROOM_C : landed == to;
				if (ok) {
					s_od.crossOk++;
					run.odCrossFails = 0;
					if (k == 2) {
						zForgetBotPlanHistory(bot.guid, "teleport");
					}
				} else {
					s_od.crossFails++;
					run.odCrossFails++;
				}
				bot.currentPos = landed;
				bot.lastPos = landed;
				botlog::debug("[EVENT] devo cross bot='{}' guid={} step={} crossing={} chest={} from=({},{},{}) to=({},{},{}) -> {} landed=({},{},{}) room={} fails={}",
				                bot.name, bot.guid, what, k, key, from.x, from.y, from.z, to.x, to.y, to.z, ok ? "ok" : "fail", landed.x, landed.y, landed.z,
				                devoRoomOf(landed), run.odCrossFails);
				return true;
			}
			if (here.z != chestPos.z || evCheb(here, chestPos) > 1) {
				approach(chestPos, 1);
				if (now - run.odChestSinceMs > 60000) {
					return giveUp("chest_unreachable");
				}
				return true;
			}
			const auto tile = g_game().map.getTile(chestPos);
			std::shared_ptr<Item> chest;
			if (tile) {
				if (const auto* items = tile->getItemList()) {
					for (const auto &it : *items) {
						if (it) {
							chest = it;
							break;
						}
					}
				}
			}
			if (!chest) {
				return giveUp("no_chest");
			}
			const auto dir = getDirectionTo(here, chestPos, false);
			if (player->getDirection() != dir) {
				botTurn(player, dir);
			}
			g_actions().useItem(player, chestPos, static_cast<uint8_t>(std::clamp(tile->getThingIndex(chest), 0, 255)), chest, false);
			run.odChestTries++;
			run.odChestTry[ci]++;
			run.odChestMask = odChestMask(player);
			run.odClaimed = odStatueClaimed(player);
			run.odReadMs = now;
			const bool taken = (run.odChestMask & (1u << ci)) != 0;
			if (taken) {
				s_od.chests++;
				s_od.chestBy[static_cast<size_t>(ci)]++;
			} else if (run.odChestTry[ci] >= CHEST_TRIES) {
				s_od.chestFails++;
				s_od.chestFailBy[static_cast<size_t>(ci)]++;
			}
			botlog::debug("[EVENT] devo chest bot='{}' guid={} chest={} claimed={} try={} lvl={} occ={} mask={} room={}", bot.name, bot.guid, key, taken ? 1 : 0,
			                run.odChestTry[ci], player->getLevel(), s_od.dvOcc, run.odChestMask, room);
			run.nextActMs = now + uniform_random(1200, 2000);
			return true;
		}
		case Act::PATROL:
			if (ev == EventId::ORCS_ISLAND) {
				return patrol(kOrPatrol, OR_PATROL_N);
			}
			if (ev == EventId::ORCS_FEEDING) {
				if (!inCave) {
					return true;
				}
				// The Orgers respawn at random cave tiles never within 7 of a player, so after the first minutes
				// none is left along the patrol (arm 1: 12 bots, orgerKills flat at 10 for 15 min, orgersLive=40):
				// walk to the nearest live one on this floor (the census, 10 s old at most), as a player roams
				// the cave looking for them; none on this floor: the patrol.
				Position best {};
				int32_t bestD = INT32_MAX;
				for (const auto &op : s_od.orgerPos) {
					if (op.z == here.z && evCheb(op, here) < bestD) {
						bestD = evCheb(op, here);
						best = op;
					}
				}
				// None on this floor: the other floor's (holes down, ladders up); none anywhere on z12: back up to
				// the patrol (all on z11).
				const bool otherFloor = std::ranges::any_of(s_od.orgerPos, [&](const Position &op) { return op.z != here.z; });
				if (best.x == 0 && (otherFloor || here.z == 12)) {
					if (run.odStepFails >= 6) {
						return fail("floor_stuck");
					}
					return changeFloor(otherFloor ? "orgers" : "patrol");
				}
				if (best.x != 0 && bestD > 3) {
					if (now >= run.nextWalkMs) {
						run.nextWalkMs = now + uniform_random(4000, 7000);
						s_od.orgerSeeks++;
						if (bestD <= 10) {
							if (player->listWalkDir.empty()) {
								goTo(bot, best, 2);
							}
						} else {
							eventWalkTo(bot, run, best);
						}
					}
					return true;
				}
				return patrol(kOrCavePatrol, OR_PATROL_N);
			}
			if (ev == EventId::DEVO_INCARNATION) {
				// Wait by the spawn: the incarnation rises there again (devovorga.lua respawn).
				const auto &inc = kDevoInc[std::min<size_t>(run.site, 4)];
				const Position w = inc.wait.x != 0 ? inc.wait : inc.spawn;
				if (here.z != w.z || evCheb(here, w) > (inc.wait.x != 0 ? 2 : 4)) {
					approach(w, inc.wait.x != 0 ? 2 : 3);
				}
				return true;
			}
			if (ev == EventId::ORCS_SCHNITZEL) {
				// Among the spawns, a few tiles off the boss (they respawn on random lair tiles).
				const Position spot(static_cast<uint16_t>(kOrLair.x0 + 2 + (run.patrolIdx % 3) * 4), static_cast<uint16_t>(kOrLair.y0 + 2 + (run.patrolIdx / 3 % 3) * 3), 10);
				if (evCheb(spot, here) <= 1 || now >= run.nextWalkMs) {
					run.patrolIdx++;
					run.nextWalkMs = now + uniform_random(5000, 9000);
					approach(spot, 1);
				}
				return true;
			}
			return true;
		default:
			return true;
	}
}

// The way out (LEAVE): every site's way out is a walk-on teleport tile (the pier, the cave exit, the lair exit
// teleport, an incarnation lair's gate, the reward room's exit), then the authored ride home where there is one.
bool BotEngine::eventOdLeave(BotState &bot, EventRun &run) {
	const auto* site = eventSite(run);
	if (!site) {
		endEventRun(bot, "left", false);
		return false;
	}
	auto &t = run.leaveTries;
	const Position here = bot.currentPos;
	auto stepOut = [&](const Position &tile, const Position &nearPos, const char* what, bool local = false) {
		// The planner walk to nearPos stops up to 3 tiles short (debug run: (33783,31091,11), 4 from the cave exit,
		// walked out four times and ended exit_stuck), so near the front tile is near enough: the STEP leg walks
		// the last tiles next to the exit itself.
		const bool at = here.z == tile.z && (evCheb(here, tile) <= 3 || (evCheb(here, nearPos) <= 3 && evCheb(here, tile) <= 6));
		if (at && t.step < botevent::MAX_STEP_TRIES) {
			botevent::Site s = *site;
			s.gate = toPt(tile);
			eventStartLeg(bot, run, Leg::STEP, s, true);
			return true;
		}
		if (!at && local && here.z == tile.z && evCheb(here, tile) <= 14) {
			// a room built at run time (the feast arena / lever room, the games' rooms): a live walk, as PERFORM walks there;
			// the planner walk queued nothing there (debug run: 4 walk-outs in 4 s from (33800,31119,10), exit_stuck)
			const auto pl = bot.getPlayer();
			const int64_t nowMs = OTSYS_TIME();
			if (pl && t.walk < botevent::MAX_WALK_TRIES * 3) {
				if (nowMs >= run.nextWalkMs && pl->listWalkDir.empty()) {
					run.nextWalkMs = nowMs + 2500;
					t.walk++;
					goTo(bot, tile, 1);
					botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-out-local exit={} to=({},{},{}) try={}", bot.name, bot.guid, botevent::eventName(run.ev), what,
					                tile.x, tile.y, tile.z, t.walk);
				}
				return true;
			}
		}
		if (!at && t.walk < botevent::MAX_WALK_TRIES) {
			t.walk++;
			eventWalkTo(bot, run, nearPos);
			botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-out exit={} to=({},{},{}) try={}", bot.name, bot.guid, botevent::eventName(run.ev), what, nearPos.x,
			                nearPos.y, nearPos.z, t.walk);
			return true;
		}
		s_od.exitStuck++;
		endEventRun(bot, "exit_stuck", true);
		return false;
	};
	// A new area on the way out (lair -> reward room -> Vengoth) gets its own exit tries.
	auto newArea = [&](uint8_t area) {
		if (run.odLeaveArea != area) {
			run.odLeaveArea = area;
			t = {};
		}
	};
	// #68 routes: out of the reward rooms by the exit of the room the bot is in (A, Bs, C); from Bn (no exit) back
	// over the destination-less teleport into A; standing on such a teleport, off it (A's side, or Bs's for the
	// Bn/Bs one, whose exit is nearer).
	auto rewardOut = [&]() -> bool {
		using namespace botevent::devo;
		const int32_t room = devoRoomOf(here);
		int32_t onCross = -1;
		for (int32_t k = 0; k < 2; ++k) {
			onCross = here == kDevoCross[k].tile ? k : onCross;
		}
		const auto player = bot.getPlayer();
		if (player && (onCross >= 0 || room == ROOM_BN)) {
			const int64_t nowMs = OTSYS_TIME();
			if (run.odCrossFails >= 12) { // crossing attempts on the way out (not the exit's step tries)
				s_od.exitStuck++;
				endEventRun(bot, "exit_stuck", true);
				return false;
			}
			Position to = onCross >= 0 ? (onCross == 0 ? kDevoCross[0].low : kDevoCross[1].high) : kDevoCross[0].tile;
			if (onCross < 0 && (here.z != to.z || evCheb(here, to) > 1)) {
				if (player->listWalkDir.empty() && nowMs >= run.nextWalkMs) {
					run.nextWalkMs = nowMs + 3000;
					goTo(bot, kDevoCross[0].high, 0);
				}
				return true;
			}
			if (nowMs - run.odStepMs < 1200) {
				return true;
			}
			run.odStepMs = nowMs;
			run.odCrossFails++;
			if (!player->listWalkDir.empty()) {
				player->listWalkDir.clear();
				player->stopEventWalk();
			}
			g_game().internalMoveCreature(player, getDirectionTo(here, to, false), FLAG_NOLIMIT);
			const Position landed = player->getPosition();
			const bool ok = landed == to;
			(ok ? s_od.crossOk : s_od.crossFails)++;
			bot.currentPos = landed;
			bot.lastPos = landed;
			botlog::debug("[EVENT] devo cross bot='{}' guid={} step={} crossing={} chest=- from=({},{},{}) to=({},{},{}) -> {} landed=({},{},{}) room={} fails={}",
			                bot.name, bot.guid, onCross >= 0 ? "off-out" : "on-out", onCross >= 0 ? onCross : 0, here.x, here.y, here.z, to.x, to.y, to.z,
			                ok ? "ok" : "fail", landed.x, landed.y, landed.z, devoRoomOf(landed), run.odCrossFails);
			return true;
		}
		const int32_t r = room == ROOM_NONE ? ROOM_A : exitRoom(room);
		return stepOut(kDevoRoomExit[r], kDevoRoomExitFront[r], "reward_exit");
	};
	auto rideHome = [&](uint32_t legId, const Position &dock) {
		if (t.script > 0 && (here.z != dock.z || evCheb(here, dock) > 4)) {
			endEventRun(bot, run.lastAct.empty() ? "left" : run.lastAct.c_str(), false); // the ride took the bot home
			return false;
		}
		if (here.z == dock.z && evCheb(here, dock) <= 4 && t.script < botevent::MAX_SCRIPT_TRIES) {
			botevent::Site s = *site;
			s.backScriptId = legId;
			if (eventStartLeg(bot, run, Leg::SCRIPT, s, true)) {
				return true;
			}
		}
		if (t.walk < botevent::MAX_WALK_TRIES && t.script == 0) {
			t.walk++;
			eventWalkTo(bot, run, dock);
			botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-out to=({},{},{}) dock try={}", bot.name, bot.guid, botevent::eventName(run.ev), dock.x, dock.y,
			                dock.z, t.walk);
			return true;
		}
		s_od.exitStuck++;
		endEventRun(bot, "exit_stuck", true);
		return false;
	};
	// A round the core ends by itself (the whack field, the contest booths, the race track): wait for it, 2 min at most.
	auto waitRound = [&](uint8_t area, const char* what) {
		newArea(area);
		const int64_t nowMs = OTSYS_TIME();
		if (t.walk == 0) {
			t.walk = 1;
			run.odWaitMs = nowMs;
		}
		if (nowMs - run.odWaitMs < 120000) {
			return true;
		}
		botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=wait-round what={} -> stuck", bot.name, bot.guid, botevent::eventName(run.ev), what);
		s_od.exitStuck++;
		endEventRun(bot, "exit_stuck", true);
		return false;
	};
	switch (run.ev) {
		case EventId::DEVO_GIRL:
		case EventId::DEVO_LAIR:
			if (kDvChamberBox.contains(toPt(here))) {
				newArea(11);
				return stepOut(kDvExit, kDvExitFront, "chamber_exit", true);
			}
			if (here.z == kDvAbove.z && evCheb(here, kDvAbove) <= 14) {
				// thrown up to the z9 cave: its only way is the hole back down, then the chamber's exit
				newArea(12);
				Position hole = odHoleNear(kDvHoleGuess, 4);
				if (hole.x == 0) {
					hole = odHoleNear(here, 8);
				}
				if (hole.x != 0) {
					return stepOut(hole, hole, "lair_hole");
				}
			}
			if (kDevoVengoth.contains(toPt(here)) || run.odLeaveArea >= 11) {
				newArea(13);
				return rideHome(DEVO_BACK_LEG, kDevoHarlowDock);
			}
			break;
		case EventId::ORCS_FEAST: {
			const auto bp = toPt(here);
			if (kFtArena.contains(bp)) {
				newArea(14);
				return stepOut(kFtArenaExit, kFtWait, "arena_exit", true);
			}
			if (kFtLobbyBox.contains(bp)) {
				newArea(15);
				return stepOut(kFtLobbyExit, Position(33768, 31115, 10), "lobby_exit", true);
			}
		}
			[[fallthrough]];
		case EventId::ORCS_GAMES:
			if (run.ev == EventId::ORCS_GAMES) {
				const auto bp = toPt(here);
				if (kWhField.contains(bp)) {
					return waitRound(16, "whack");
				}
				if (kSaBooths.contains(bp) && here.y == 31073) {
					return waitRound(17, "sausage");
				}
				if (kRcTrack.contains(bp)) {
					return waitRound(18, "race");
				}
				if (kWhPlat.contains(bp)) {
					newArea(19);
					return stepOut(kWhExit, Position(33858, 31114, 7), "whack_exit", true);
				}
				if (kSaRoom.contains(bp)) {
					newArea(20);
					return stepOut(kSaExit, Position(33884, 31077, 7), "sausage_exit", true);
				}
				if (kRcLobby.contains(bp)) {
					newArea(21);
					return stepOut(kRcExit, Position(33767, 31082, 10), "race_exit", true);
				}
			}
			[[fallthrough]];
		case EventId::ORCS_ISLAND:
		case EventId::ORCS_FEEDING:
			if (kOrCave.contains(toPt(here)) && here.z == 12) {
				// The second floor first: up the nearest ladder (a planner walk cannot, the cave is built at run time).
				newArea(4);
				const Position link = orNearestLink(here);
				const auto player = bot.getPlayer();
				if (evCheb(link, here) > 1) {
					if (t.walk < botevent::MAX_WALK_TRIES && player && player->listWalkDir.empty()) {
						t.walk++;
						if (evCheb(link, here) <= 10) {
							goTo(bot, link, 1);
						} else {
							eventWalkTo(bot, run, link);
						}
						botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-out exit=ladder to=({},{},{}) try={}", bot.name, bot.guid, botevent::eventName(run.ev),
						                link.x, link.y, link.z, t.walk);
						return true;
					}
					if (t.walk < botevent::MAX_WALK_TRIES) {
						return true;
					}
				} else if (const auto ladder = tileItemIf(link, isLadderId); player && ladder && t.step < botevent::MAX_STEP_TRIES) {
					t.step++;
					const auto tile = g_game().map.getTile(link);
					g_actions().useItem(player, link, static_cast<uint8_t>(std::clamp(tile ? tile->getThingIndex(ladder) : 0, 0, 255)), ladder, false);
					const Position landed = player->getPosition();
					const bool up = landed.z < here.z;
					if (up) {
						zForgetBotPlanHistory(bot.guid, "teleport");
						bot.currentPos = landed;
						bot.lastPos = landed;
						s_od.ladderUps++;
					} else {
						s_od.floorFails++;
					}
					botlog::debug("[EVENT] od step bot='{}' guid={} ev={} what=ladder_up why=leave tile=({},{},{}) -> {} landed=({},{},{}) fails={}", bot.name, bot.guid,
					                botevent::eventName(run.ev), link.x, link.y, link.z, up ? "ok" : "fail", landed.x, landed.y, landed.z, t.step);
					return true;
				}
				s_od.exitStuck++;
				endEventRun(bot, "exit_stuck", true);
				return false;
			}
			if (kOrCave.contains(toPt(here))) {
				newArea(5);
				return stepOut(kOrCaveExit, kOrCaveArrive, "cave_exit");
			}
			if (kOrIsland.contains(toPt(here))) {
				if (const auto pl = here.z == 7 ? bot.getPlayer() : nullptr) {
					orPushCelebrants(bot.guid, pl, OTSYS_TIME(), s_od.pushes);
				}
				// From the porker's sty a planner walk to the pier can queue nothing (arm orcs3: 72 NAV_WEDGED at
				// (33866,31100,7), 2 of 5 leaves from there exit_stuck): a live short walk to the middle of the island
				// first (botnavsim: sty -> mid 37-43 tiles, mid -> pier 44, PASS), then the pier as before.
				if (run.odLeaveArea != 7 && here.z == kOrPorkerFront.z && evCheb(here, kOrPorkerFront) <= 8) {
					newArea(6);
					const int64_t nowMs = OTSYS_TIME();
					if (t.walk < botevent::MAX_WALK_TRIES) {
						if (nowMs >= run.nextWalkMs) {
							run.nextWalkMs = nowMs + 4000;
							t.walk++;
							goTo(bot, kOrIslandMid, 2);
							botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-out exit=island_mid to=({},{},{}) try={}", bot.name, bot.guid,
							                botevent::eventName(run.ev), kOrIslandMid.x, kOrIslandMid.y, kOrIslandMid.z, t.walk);
						}
						return true;
					}
				}
				newArea(7);
				return stepOut(kOrPier, kOrPierNear, "pier");
			}
			break;
		case EventId::ORCS_SCHNITZEL:
			if (kOrLair.contains(toPt(here))) {
				return stepOut(kOrLairExit, kOrLairExitFront, "lair_exit");
			}
			break;
		case EventId::DEVO_INCARNATION: {
			const auto &inc = kDevoInc[std::min<size_t>(run.site, 4)];
			if (inc.site.region.contains(toPt(here))) {
				return stepOut(inc.gate, toPos(inc.site.stand), "lair_gate");
			}
			// Won while the bot stood in the lair: an eligible character's lair gate leads into the reward room
			// (devovorga.lua rewardExitGate), whose exit puts it on Vengoth: the reward run's way home.
			if (kDevoRewardRoom.contains(toPt(here))) {
				newArea(2);
				return rewardOut();
			}
			if (kDevoVengoth.contains(toPt(here)) || run.odLeaveArea >= 2) {
				newArea(3);
				return rideHome(DEVO_BACK_LEG, kDevoHarlowDock);
			}
			if (inc.site.backScriptId != 0 && evCheb(here, inc.landing) < 80) {
				return rideHome(inc.site.backScriptId, inc.landing);
			}
			break;
		}
		case EventId::DEVO_REWARD:
			if (kDevoRewardRoom.contains(toPt(here))) {
				return rewardOut();
			}
			if (kDevoVengoth.contains(toPt(here)) || t.walk > 0) {
				return rideHome(DEVO_BACK_LEG, kDevoHarlowDock);
			}
			break;
		default:
			break;
	}
	endEventRun(bot, run.lastAct.empty() ? "left" : run.lastAct.c_str(), false);
	return false;
}

// endEventRun: per-site counters, the claims, and a bot whose run ends inside (a GM drop, exit_stuck): out where
// the site's way out would have put it (awake: counted strandHome=, should stay 0; hibernated: the position only).
void BotEngine::eventOdEnd(BotState &bot, EventRun &run, const std::string &why, bool abort) {
	if (run.odItemPos.x != 0) {
		s_od.claims.erase(odTileKey(run.odItemPos));
		run.odItemPos = {};
	}
	const auto player = bot.hibernated ? nullptr : bot.getPlayer();
	if (run.ev == EventId::ORCS_SCHNITZEL && abort && (why == "stuck" || why == "exit_stuck")) {
		s_od.schnStuck[std::min<size_t>(run.site, OR_TOWNS - 1)]++;
	}
	if (run.ev == EventId::DEVO_INCARNATION && player && odDevoEligible(player)) {
		s_od.incEligible[std::min<size_t>(run.site, 4)]++;
	}
	botlog::debug("[EVENT] od end bot='{}' guid={} ev={} reason={} site={} kills={} grinds={} picks={} feeds={} enters={} chest={} chestMask={} points={}", bot.name,
	                bot.guid, botevent::eventName(run.ev), why, run.site, run.kills, run.odGrinds, run.odPicks, run.odFeeds, run.odEnters, run.odClaimed ? 1 : 0,
	                run.odChestMask, player && (run.ev == EventId::ORCS_SCHNITZEL || run.ev == EventId::ORCS_FEEDING) ? odPoints(player) : -1);
	const auto bp = toPt(bot.currentPos);
	Position home {};
	if (kOrIsland.contains(bp) || kOrCave.contains(bp)) {
		home = kOrThaisLanding;
	} else if (kOrLair.contains(bp)) {
		if (s_od.cauldron >= 0) {
			home = toPos(s_orSchnSite[static_cast<size_t>(s_od.cauldron)].home);
		} else if (const auto town = g_game().map.towns.getTown(bot.townId)) {
			home = town->getTemplePosition();
		}
	} else if (run.ev == EventId::DEVO_INCARNATION && kDevoInc[std::min<size_t>(run.site, 4)].site.region.contains(bp)) {
		home = kDevoInc[std::min<size_t>(run.site, 4)].landing;
	} else if (kDevoRewardRoom.contains(bp)) {
		home = Position(32949, 31520, 7); // the reward room's exits put you on Vengoth (devovorga.lua POS.vengothLanding)
	} else if (kDvChamberBox.contains(bp) || (bot.currentPos.z == kDvAbove.z && evCheb(bot.currentPos, kDvAbove) <= 14)) {
		home = Position(32949, 31520, 7); // the chamber's exit: the Vengoth gate's landing
	} else if (kFtArena.contains(bp) || kFtLobbyBox.contains(bp) || kRcLobby.contains(bp) || kRcTrack.contains(bp) || kWhPlat.contains(bp) || kWhField.contains(bp)
	           || kSaRoom.contains(bp) || kSaBooths.contains(bp)) {
		home = kOrThaisLanding; // the festival's rooms: out to Thais as the island's way out would
	}
	if (run.ev == EventId::DEVO_LAIR) {
		if (why == "death") {
			s_od.lairDeaths++;
		}
	}
	if (run.odLanePos.x != 0) {
		s_od.claims.erase(odTileKey(run.odLanePos));
		run.odLanePos = {};
	}
	if (run.ev == EventId::ORCS_GAMES || run.ev == EventId::ORCS_FEAST) {
		botlog::debug("[EVENT] od games-end bot='{}' guid={} ev={} reason={} games={} yields={} feasts={} festive=+{}", bot.name, bot.guid, botevent::eventName(run.ev),
		                why, run.odGames, run.odYields, run.odFeasts, player ? odFestive(player) - run.odFestive0 : -1);
	} else if (run.ev == EventId::DEVO_GIRL || run.ev == EventId::DEVO_LAIR) {
		botlog::debug("[EVENT] od devo-end bot='{}' guid={} ev={} reason={} greeted={} kills={} stage={} sub='{}'", bot.name, bot.guid, botevent::eventName(run.ev), why,
		                run.odGreeted ? 1 : 0, run.kills, s_od.dvStage, s_od.dvSub);
	}
	if (home.x == 0 || why == "death") {
		return;
	}
	const Position from = bot.currentPos;
	if (!player) {
		bot.currentPos = home;
		bot.lastPos = home;
		syncTownIdToPos(bot);
		botlog::debug("[EVENT] od virtual-home bot='{}' guid={} ev={} reason={} from=({},{},{}) to=({},{},{})", bot.name, bot.guid, botevent::eventName(run.ev), why,
		                from.x, from.y, from.z, home.x, home.y, home.z);
		return;
	}
	const bool moved = botEngineTeleport("od_home", player, home, false) == RETURNVALUE_NOERROR;
	s_od.strandHome++;
	botlog::debug("[EVENT] od strand-home bot='{}' guid={} ev={} reason={} from=({},{},{}) to=({},{},{}) ok={} total={}", bot.name, bot.guid,
	                botevent::eventName(run.ev), why, from.x, from.y, from.z, home.x, home.y, home.z, moved ? 1 : 0, s_od.strandHome);
	if (moved) {
		g_game().addMagicEffect(home, CONST_ME_TELEPORT);
		bot.currentPos = player->getPosition();
		bot.lastPos = bot.currentPos;
		bot.hasWalkTarget = false;
		clearPlannerWalk(bot.guid);
		if (bot.fcState != FloorChangeState::NONE) {
			resetFloorChange(bot);
		}
		syncTownIdToPos(bot);
	}
}

std::string BotEngine::eventOdStatus() const {
	return fmt::format("  orcsoberfest world: kv={} active={} tent={} cauldron={} '{}' at=({},{},{}) knownSec={} islandLive={} orgersLive={}\n"
	                   "  devovorga world: kv={} active={} occ={} stage={} rumbled={} s2done={} sub='{}' result={} portals={} reward={} alive={}{}{}{}{}\n"
	                   "  od loops: island[{}]\n    schnitzel[{}]\n    feeding[{}]\n    incarnation[{}]\n    reward[{}]\n    games[{}]\n    feast[{}]\n    girl[{}]\n    lair[{}]\n",
	                   s_od.orKvFound ? 1 : 0, s_od.orKvActive ? 1 : 0, s_od.tent ? 1 : 0, s_od.cauldron, s_od.cauldron >= 0 ? kOrTowns[s_od.cauldron].name : "-",
	                   s_od.cauldronPos.x, s_od.cauldronPos.y, s_od.cauldronPos.z, s_od.cauldronSinceMs ? (OTSYS_TIME() - s_od.cauldronSinceMs) / 1000 : -1,
	                   s_od.islandLive, s_od.orgersLive, s_od.dvKvFound ? 1 : 0, s_od.dvKvActive ? 1 : 0, s_od.dvOcc, s_od.dvStage, s_od.dvRumbled ? 1 : 0,
	                   s_od.dvS2done ? 1 : 0, s_od.dvSub, s_od.dvResult, odPortalsOpen() ? 1 : 0, odRewardOpen() ? 1 : 0, s_od.incAlive[0] ? 1 : 0,
	                   s_od.incAlive[1] ? 1 : 0, s_od.incAlive[2] ? 1 : 0, s_od.incAlive[3] ? 1 : 0, s_od.incAlive[4] ? 1 : 0, odLoopStr(EventId::ORCS_ISLAND),
	                   odLoopStr(EventId::ORCS_SCHNITZEL), odLoopStr(EventId::ORCS_FEEDING), odLoopStr(EventId::DEVO_INCARNATION), odLoopStr(EventId::DEVO_REWARD),
	                   odLoopStr(EventId::ORCS_GAMES), odLoopStr(EventId::ORCS_FEAST), odLoopStr(EventId::DEVO_GIRL), odLoopStr(EventId::DEVO_LAIR));
}

// =============================================================================================
// Last Creep Standing: the world adapter, the join gate, the round, the way out
// =============================================================================================

// Every 5 s: the scheduler's window, the core's world (nextTs / roundOn / wins, last_creep_standing.lua), Casper on the
// map, the stage map loaded (the white floor at its centre). The eight teleporters go on the bots' avoid list while
// the stage is there: a bot walking the chamber to its own gate never steps on a wrong one by the way.
void BotEngine::eventLcsWorldTick(int64_t nowMs) {
	if (nowMs < s_lcs.nextMs) {
		return;
	}
	s_lcs.nextMs = nowMs + 5000;
	const bool forced = s_ev.forcedUntil[evIdx(EventId::LCS_ROUND)] > nowMs;
	const bool kvWas = s_lcs.kvActive, worldWas = s_lcs.world, roundWas = s_lcs.roundOn, casperWas = s_lcs.casper, builtWas = s_lcs.built;
	const int64_t nextWas = s_lcs.nextTs;
	const int32_t winsWas = s_lcs.wins, heldWas = s_lcs.held;
	const auto lcsView = botcompat::eventView("last_creep_standing");
	s_lcs.kvFound = lcsView.found;
	s_lcs.kvActive = lcsView.active;
	if (s_lcs.kvActive || forced) {
		const auto w = g_kv().scoped("last_creep_standing")->get("world");
		s_lcs.world = w && std::holds_alternative<MapType>(w->getVariant());
		if (s_lcs.world) {
			const auto &m = std::get<MapType>(w->getVariant());
			const auto num = [&m](const std::string &k) -> int64_t {
				const auto it = m.find(k);
				return it != m.end() && it->second ? std::llround(it->second->getNumber()) : 0;
			};
			const auto it = m.find("roundOn");
			s_lcs.roundOn = it != m.end() && it->second
				&& (std::holds_alternative<BooleanType>(it->second->getVariant()) ? it->second->get<BooleanType>() : it->second->getNumber() != 0.0);
			s_lcs.nextTs = num("nextTs");
			s_lcs.wins = static_cast<int32_t>(num("wins"));
			s_lcs.held = static_cast<int32_t>(num("held"));
			s_lcs.result = static_cast<int32_t>(num("result"));
		}
		s_lcs.casper = lcsCasperNpc() != nullptr;
		s_lcs.built = lcsGroundId(kLcsCenter) == kLcsWhite;
	} else {
		s_lcs.world = s_lcs.roundOn = s_lcs.casper = false;
		s_lcs.built = lcsGroundId(kLcsCenter) == kLcsWhite; // the map stays loaded after the window
		s_lcs.nextTs = 0;
		s_lcs.result = -1;
	}
	if (builtWas != s_lcs.built) {
		s_lcsAvoid.clear();
		if (s_lcs.built) {
			for (const auto &g : kLcsGate) {
				s_lcsAvoid.push_back(g);
			}
		}
		applyBotAvoidTiles();
	}
	if (kvWas != s_lcs.kvActive || worldWas != s_lcs.world || roundWas != s_lcs.roundOn || casperWas != s_lcs.casper || builtWas != s_lcs.built
	    || nextWas != s_lcs.nextTs || winsWas != s_lcs.wins || heldWas != s_lcs.held) {
		botlog::debug("[EVENT] lcs world kv={} active={} world={} casper={} built={} roundOn={} nextIn={}s wins={}/{} result={} window={} avoid={}",
		                s_lcs.kvFound ? 1 : 0, s_lcs.kvActive ? 1 : 0, s_lcs.world ? 1 : 0, s_lcs.casper ? 1 : 0, s_lcs.built ? 1 : 0, s_lcs.roundOn ? 1 : 0,
		                s_lcs.nextTs ? s_lcs.nextTs - static_cast<int64_t>(std::time(nullptr)) : -1, s_lcs.wins, s_lcs.held, s_lcs.result, lcsWindowOpen() ? 1 : 0,
		                s_lcsAvoid.size());
	}
}

// The join's extra gates: awake only (the wand, the outfit and the teleporters are the player's own), and only while
// the bot can still reach the carpet before the round starts (the trip x2 + 60 s; a running round takes nobody).
bool BotEngine::eventLcsJoinGate(BotState &bot, const std::shared_ptr<Player> &player, botevent::JoinIn &in, int32_t forceRoll) {
	if (bot.hibernated || !player) {
		s_lcs.joinAsleep++;
		return false;
	}
	if (forceRoll > 0 || s_ev.forcedUntil[evIdx(EventId::LCS_ROUND)] > OTSYS_TIME() || in.roll > in.chancePct) {
		return true;
	}
	const int64_t nowTs = static_cast<int64_t>(std::time(nullptr));
	const bool here = bot.townId == kLcsSite.townId;
	const int32_t tiles = evCheb(bot.currentPos, toPos(kLcsSite.stand));
	const int64_t etaS = botevent::virtualEtaMs(here ? tiles : std::min(tiles, 300), here ? 0 : 1) / 1000 * 2 + 60;
	if (s_lcs.roundOn || !botevent::lcs::joinWindow(nowTs, s_lcs.nextTs, etaS)) {
		s_lcs.joinLate++;
		botlog::debug("[EVENT] lcs late bot='{}' guid={} town={} tiles={} etaS={} roundOn={} startsIn={}s total={}", bot.name, bot.guid, bot.townId, tiles, etaS,
		                s_lcs.roundOn ? 1 : 0, s_lcs.nextTs ? s_lcs.nextTs - nowTs : -1, s_lcs.joinLate);
		return false;
	}
	return true;
}

// One perform tick. Off the stage: the wand from Casper, then a free tile of his carpet until the round takes the
// bot. On the stage (the core teleports it there, and onto the white floor each cycle): the wand, then the teleporter
// of the form it gave; in a side room it waits for the next cycle. Kicked back to Casper's room or won (the reward
// room): the run is over.
bool BotEngine::eventLcsPerform(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player) {
	const int64_t now = OTSYS_TIME();
	const Position here = player->getPosition();
	const bool onStage = kLcsStage.contains(toPt(here));
	if (now < run.nextActMs) {
		return true;
	}
	run.nextActMs = now + (onStage ? 200 : 600);
	const int64_t nowTs = static_cast<int64_t>(std::time(nullptr));
	const int32_t room = onStage ? lcsRoomOf(here) : -1;
	const bool inReward = kLcsReward.contains(toPt(here));

	// The round the run waits for: the earliest announced start (a GM round may come before the calendar's), and
	// the run's time stretched to cover it (the join window opens 15 minutes before, the run may be shorter).
	if (!run.lcsRoundSeen && s_lcs.nextTs > 0 && (run.lcsRoundTs == 0 || s_lcs.nextTs < run.lcsRoundTs)) {
		run.lcsRoundTs = s_lcs.nextTs;
	}
	if (!run.lcsRoundSeen && run.lcsRoundTs > 0 && run.lcsRoundTs - nowTs <= botevent::lcs::ANNOUNCE_S + 60) {
		const int64_t need = now + (run.lcsRoundTs + 30 - nowTs) * 1000;
		if (need > run.performUntilMs) {
			if (!run.lcsDeadlineSet) {
				botlog::debug("[EVENT] lcs wait bot='{}' guid={} startsIn={}s runLeft={}s -> {}s realOnCarpet={}", bot.name, bot.guid, run.lcsRoundTs - nowTs,
				                (run.performUntilMs - now) / 1000, (need - now) / 1000, lcsRealOnCarpet());
			}
			run.lcsDeadlineSet = true;
			run.performUntilMs = need;
		}
	}

	// What the round did since the last tick.
	if (onStage && !run.lcsRoundSeen) {
		run.lcsRoundSeen = true;
		s_lcs.roundsJoined++;
		run.talkStep = 0;
		bot.hasWalkTarget = false;
		clearPlannerWalk(bot.guid);
		botlog::debug("[EVENT] lcs round bot='{}' guid={} on=stage at=({},{},{}) waitedSec={} total={}", bot.name, bot.guid, here.x, here.y, here.z,
		                (now - run.arrivedMs) / 1000, s_lcs.roundsJoined);
		castLog(bot, "EVENT: Kurik's round: on the stage");
	}
	if (room >= 0 && room != run.lcsRoomPrev) {
		run.lcsGates++;
		s_lcs.gatesOk++;
		run.lcsStepMs = 0;
		run.lcsWandMs = 0;
		botlog::debug("[EVENT] lcs gate bot='{}' guid={} dir={} gates={} wands={} total={}", bot.name, bot.guid, botevent::lcs::DIRS[room], run.lcsGates, run.lcsWands,
		                s_lcs.gatesOk);
	}
	run.lcsRoomPrev = static_cast<int8_t>(room);
	if (room >= 0 || !onStage) {
		run.lcsReactMs = 0; // safe (or off the stage): the next cycle's teleport starts a new reaction
	}
	if (inReward && run.lcsRoundSeen && !run.lcsWon) {
		run.lcsWon = true;
		s_lcs.roundsWon++;
		botlog::debug("[EVENT] lcs won bot='{}' guid={} gates={} wands={} gateFails={} total={}", bot.name, bot.guid, run.lcsGates, run.lcsWands, run.lcsGateFails,
		                s_lcs.roundsWon);
		castLog(bot, "EVENT: Kurik's round won");
	}
	// The round started without the bot (the core's bot cap, or it never reached the carpet in time).
	const bool missed = !run.lcsRoundSeen && run.lcsRoundTs > 0 && nowTs > run.lcsRoundTs + 20 && !onStage;

	const int32_t form = onStage && room < 0 ? botevent::lcs::dirOfLook(player->getCurrentOutfit().lookType) : -1;
	const auto wand = g_game().findItemOfType(player, kLcsWand, true, -1);
	botevent::Ctx c;
	c.active = eventPerformActive(bot, run);
	c.stage = 1;
	c.performLeftMs = run.performUntilMs - now;
	c.npcTalking = run.talkStep != 0;
	c.lcsWand = wand != nullptr;
	c.lcsInRound = onStage;
	c.lcsOnWhite = onStage && lcsGroundId(here) == kLcsWhite;
	c.lcsFormKnown = form >= 0;
	c.lcsSafe = room >= 0;
	c.lcsDone = (run.lcsRoundSeen && !onStage) || missed;
	const auto d = botevent::decide(botevent::lcsRound(), c);
	if (run.lastAct != botevent::actName(d.act)) {
		run.lastAct = botevent::actName(d.act);
		castLog(bot, fmt::format("EVENT: {} ({})", run.lastAct, d.why));
		if (d.act != Act::WAIT) {
			botlog::debug("[EVENT] act bot='{}' guid={} ev=lcs_round act={} why={} form={} wand={} stage={} room={} at=({},{},{})", bot.name, bot.guid, run.lastAct,
			                d.why, form >= 0 ? botevent::lcs::DIRS[form] : "-", c.lcsWand ? 1 : 0, onStage ? 1 : 0, room, here.x, here.y, here.z);
		}
	}
	auto lcsFail = [&](const char* why) {
		s_lcs.fails[why]++;
		botlog::debug("[EVENT] lcs fail bot='{}' guid={} reason={} talks={} at=({},{},{})", bot.name, bot.guid, why, run.lcsTalkTries, here.x, here.y, here.z);
		run.talkStep = 0;
		run.phase = Phase::LEAVE;
		run.lastAct = std::string("lcs_") + why;
		run.leaveTries = {};
	};

	switch (d.act) {
		case Act::LEAVE: {
			const char* why = d.why;
			if (missed && !run.lcsRoundSeen) {
				s_lcs.missedRound++;
				why = "round_missed";
			} else if (run.lcsRoundSeen && !run.lcsWon) {
				s_lcs.roundsOut++;
			}
			run.phase = Phase::LEAVE;
			run.lastAct = why;
			run.leaveTries = {};
			run.talkStep = 0;
			botlog::debug("[EVENT] leave bot='{}' guid={} ev=lcs_round reason={} sec={} round={} won={} gates={} wands={} gateFails={} wins={}/{}", bot.name, bot.guid,
			                why, (now - run.joinedMs) / 1000, run.lcsRoundSeen ? 1 : 0, run.lcsWon ? 1 : 0, run.lcsGates, run.lcsWands, run.lcsGateFails, s_lcs.wins,
			                s_lcs.held);
			return true;
		}
		case Act::TALK: {
			// Casper's own keywords (npc/casper.lua): "change" hands out the Shapechanger (once per character).
			const auto casper = lcsCasperNpc();
			if (!casper) {
				run.talkStep = 0;
				if (run.lcsAbsentMs == 0) {
					run.lcsAbsentMs = now;
				} else if (now - run.lcsAbsentMs > 60000) {
					lcsFail("npc_absent");
				}
				return true;
			}
			run.lcsAbsentMs = 0;
			const Position cp = casper->getPosition();
			if (run.talkStep == 0) {
				if (cp.z != here.z || evCheb(cp, here) > 2) {
					if (player->listWalkDir.empty()) {
						goTo(bot, cp, 1);
					}
					return true;
				}
				botSayLocal(player, "hi");
				run.talkStep = 1;
				run.nextActMs = now + uniform_random(1800, 2600);
				s_lcs.talks++;
				botlog::debug("[EVENT] lcs talk bot='{}' guid={} lines=hi,change,bye casperDist={} try={}", bot.name, bot.guid, evCheb(cp, here), run.lcsTalkTries + 1);
				return true;
			}
			static const char* kLines[2] = { "change", "bye" };
			if (run.talkStep <= 2) {
				botSayToNpc(player, kLines[run.talkStep - 1]);
				run.talkStep++;
				run.nextActMs = now + uniform_random(1800, 2800);
				return true;
			}
			run.talkStep = 0;
			if (wand) {
				s_lcs.wandsGot++;
				botlog::debug("[EVENT] lcs wand bot='{}' guid={} talks={} total={}", bot.name, bot.guid, run.lcsTalkTries + 1, s_lcs.wandsGot);
				castLog(bot, "EVENT: got Casper's shapechanger");
			} else if (++run.lcsTalkTries >= 3) {
				lcsFail("wand_refused"); // the core gives one per character (player KV last_creep_standing/wand): this one lost it
			}
			return true;
		}
		case Act::USE_WAND: {
			if (!wand) {
				return true;
			}
			if (run.lcsReactMs == 0) {
				// The teleport onto the white floor, then the wand: a player's reaction, not the same tick (own default).
				run.lcsReactMs = now + uniform_random(botevent::lcs::REACT_MIN_MS, botevent::lcs::REACT_MAX_MS);
			}
			if (now < run.lcsReactMs || (run.lcsWandMs != 0 && now - run.lcsWandMs < 900)) {
				return true;
			}
			if (run.lcsWandMs != 0) {
				s_lcs.wandFails++; // used, and still no form a moment later
			}
			player->stopWalk();
			bot.hasWalkTarget = false;
			Position fromPos;
			uint8_t fromStack = 0;
			g_game().internalGetPosition(wand, fromPos, fromStack);
			g_actions().useItem(player, fromPos, fromStack, wand, false);
			run.lcsWandMs = now;
			run.lcsWands++;
			s_lcs.wands++;
			return true;
		}
		case Act::GATE: {
			run.lcsWandMs = 0;
			const Position gate = kLcsGate[form];
			const int32_t dist = evCheb(here, gate);
			if (dist <= 1 && here.z == gate.z) {
				if (run.lcsStepMs != 0 && now - run.lcsStepMs < 600) {
					return true;
				}
				if (run.lcsStepMs != 0) {
					run.lcsGateFails++;
					s_lcs.gateFails++; // stepped on, and still in the chamber
					botlog::debug("[EVENT] lcs gate-fail bot='{}' guid={} dir={} at=({},{},{}) look={} total={}", bot.name, bot.guid, botevent::lcs::DIRS[form], here.x,
					                here.y, here.z, player->getCurrentOutfit().lookType, s_lcs.gateFails);
				}
				player->stopWalk();
				g_game().internalMoveCreature(player, getDirectionTo(here, gate, false), FLAG_NOLIMIT);
				run.lcsStepMs = now;
				return true;
			}
			if (player->listWalkDir.empty() || now - run.lcsWalkMs > 1500) {
				run.lcsWalkMs = now;
				goTo(bot, gate, 1);
			}
			return true;
		}
		case Act::WAIT:
		default: {
			if (onStage) {
				return true; // a side room between cycles, or the white floor while the core sets the cycle up
			}
			// A free tile of Casper's carpet (not his own): whoever stands on it when the round starts goes.
			const auto free = [&](const Position &p) {
				if (p == here) {
					return true;
				}
				const auto tile = g_game().map.getTile(p);
				return tile && tile->getGround() && !tile->getTopCreature() && evCheb(p, kLcsCasper) >= 1;
			};
			if (run.lcsSpot.x == 0 || (run.lcsSpot != here && !free(run.lcsSpot))) {
				run.lcsSpot = {};
				for (int32_t i = 0; i < 12 && run.lcsSpot.x == 0; ++i) {
					const Position p(static_cast<uint16_t>(uniform_random(kLcsCarpet.x0, kLcsCarpet.x1)), static_cast<uint16_t>(uniform_random(kLcsCarpet.y0, kLcsCarpet.y1)), 9);
					if (free(p)) {
						run.lcsSpot = p;
					}
				}
				if (run.lcsSpot.x == 0) {
					return true;
				}
			}
			if (here != run.lcsSpot && player->listWalkDir.empty()) {
				goTo(bot, run.lcsSpot, 0);
			}
			return true;
		}
	}
}

// The way out. On the stage (the core kicks or crowns everyone at the round's end): wait, unless no round runs. In
// Casper's room or the reward room: the generic walk home (the site's home is Darashia's temple).
bool BotEngine::eventLcsLeave(BotState &bot, EventRun &run) {
	const Position here = bot.currentPos;
	auto &t = run.leaveTries;
	if (kLcsStage.contains(toPt(here))) {
		if (s_lcs.roundOn) {
			t = {};
			return true;
		}
		if (t.walk++ < 60) { // ~60 leave ticks: the core's round end / teardown moves the bot off the stage
			return true;
		}
		s_lcs.exitStuck++;
		endEventRun(bot, "exit_stuck", true);
		return false;
	}
	const auto bp = toPt(here);
	if (kLcsSite.region.contains(bp) || kLcsCasperRoom.contains(bp)) {
		if (t.walk < botevent::MAX_WALK_TRIES) {
			t.walk++;
			eventWalkTo(bot, run, toPos(kLcsSite.home));
			botlog::debug("[EVENT] leg bot='{}' guid={} ev=lcs_round leg=walk-out to=({},{},{}) try={}", bot.name, bot.guid, kLcsSite.home.x, kLcsSite.home.y,
			                kLcsSite.home.z, t.walk);
			return true;
		}
		s_lcs.exitStuck++;
		endEventRun(bot, "exit_stuck", true);
		return false;
	}
	endEventRun(bot, run.lastAct.empty() ? "left" : run.lastAct.c_str(), false);
	return false;
}

// endEventRun: the run's line, and a bot whose run ends under Darashia on an abort (exit_stuck, a GM drop): to the
// temple (awake: counted strandHome=, should stay 0).
void BotEngine::eventLcsEnd(BotState &bot, EventRun &run, const std::string &why, bool abort) {
	botlog::debug("[EVENT] lcs end bot='{}' guid={} reason={} abort={} round={} won={} gates={} wands={} gateFails={} talkFails={} at=({},{},{})", bot.name, bot.guid, why,
	                abort ? 1 : 0, run.lcsRoundSeen ? 1 : 0, run.lcsWon ? 1 : 0, run.lcsGates, run.lcsWands, run.lcsGateFails, run.lcsTalkTries, bot.currentPos.x,
	                bot.currentPos.y, bot.currentPos.z);
	if (!abort || why == "death" || !kLcsSite.region.contains(toPt(bot.currentPos))) {
		return;
	}
	const Position home = toPos(kLcsSite.home);
	const Position from = bot.currentPos;
	const auto player = bot.hibernated ? nullptr : bot.getPlayer();
	if (!player) {
		bot.currentPos = home;
		bot.lastPos = home;
		syncTownIdToPos(bot);
		return;
	}
	const bool moved = botEngineTeleport("lcs_home", player, home, false) == RETURNVALUE_NOERROR;
	s_lcs.strandHome++;
	botlog::debug("[EVENT] lcs strand-home bot='{}' guid={} reason={} from=({},{},{}) to=({},{},{}) ok={} total={}", bot.name, bot.guid, why, from.x, from.y, from.z,
	                home.x, home.y, home.z, moved ? 1 : 0, s_lcs.strandHome);
	if (moved) {
		g_game().addMagicEffect(home, CONST_ME_TELEPORT);
		bot.currentPos = player->getPosition();
		bot.lastPos = bot.currentPos;
		bot.hasWalkTarget = false;
		clearPlannerWalk(bot.guid);
		if (bot.fcState != FloorChangeState::NONE) {
			resetFloorChange(bot);
		}
		syncTownIdToPos(bot);
	}
}

std::string BotEngine::eventLcsStatus() const {
	return fmt::format("  last creep standing world: kv={} active={} world={} casper={} built={} window={}\n  lcs loop: {}\n", s_lcs.kvFound ? 1 : 0,
	                   s_lcs.kvActive ? 1 : 0, s_lcs.world ? 1 : 0, s_lcs.casper ? 1 : 0, s_lcs.built ? 1 : 0, lcsWindowOpen() ? 1 : 0, lcsLoopStr());
}

// =============================================================================================
// Calendar events: Spring into Life, Tibia Anniversary, Bewitched, Annual Autumn Vintage,
// The Colours of Magic, Demon's Lullaby
// =============================================================================================
// The events are the core's Lua scripts (data-global/scripts/annual_events/<event>/); bots read their state the
// upstream way (EventsScheduler through botcompat::eventView, the event's own world / player KV, the map) and act
// inside them as a player does: the nests, the sewing table, the cauldron, the moulds, the vat, the powders and the
// infant are used through the core's own Actions, the NPCs are talked to, the foes fought. One node list for the six
// (botevent::calStrategy); the per-event meaning of "work", "fight", "talk" and "search" is below.
//
// Haul (own default): bots do not pick loot up, so a bot that joins an event
// whose items come from hunting (old rags, the phase's ingredient, bunches of winterberries, an envelope) is handed
// what its hunts would have dropped, once per CAL_HAUL_COOLDOWN_MS: `[EVENT] cal haul`. The tools a player buys
// (a bucket, a fishing rod, a hammer, the infant's food) the same way, once.

namespace {
	using botevent::cal::Vat;
	using botevent::cal::VatNeed;

	constexpr int64_t CAL_HAUL_COOLDOWN_MS = 2LL * 3600 * 1000; // one haul per bot and event every 2 h (own default)
	constexpr int64_t CAL_JOB_MS = 120000; // one nest / tile / target given up after 2 min of trying (own default)
	constexpr int32_t CAL_BAD_AFTER = 3; // a nest three bots gave up on is skipped by every bot (unreachable)

	// ---- Spring into Life: spring_into_life.lua NESTS (the official Spring into Life quest details), 5 per group ----------
	constexpr uint16_t kNestId = 14750;
	constexpr int32_t SP_NESTS = 70, SP_GROUPS = 14;
	const botevent::Pt kNest[SP_NESTS] = {
		{ 32732, 31639, 7 }, { 32703, 31700, 7 }, { 32623, 31629, 7 }, { 32603, 31670, 7 }, { 32694, 31584, 7 }, // Ab'Dendriel
		{ 33059, 32837, 5 }, { 33147, 32866, 4 }, { 33065, 32889, 7 }, { 33103, 32840, 3 }, { 33170, 32814, 3 }, // Ankrahmun
		{ 33210, 32453, 1 }, { 33226, 32423, 7 }, { 33229, 32395, 7 }, { 33229, 32478, 7 }, { 33202, 32395, 7 }, // Darashia
		{ 33188, 31857, 7 }, { 33240, 31876, 7 }, { 33219, 31925, 7 }, { 33271, 31806, 6 }, { 33298, 31750, 7 }, // Edron
		{ 32317, 32844, 5 }, { 32298, 32877, 3 }, { 32384, 32802, 7 }, { 32260, 32893, 7 }, { 32330, 32755, 6 }, // Liberty Bay
		{ 32364, 32180, 4 }, { 32375, 32205, 7 }, { 32293, 32247, 7 }, { 32428, 32268, 5 }, { 32310, 32265, 7 }, // Thais
		{ 32552, 32777, 7 }, { 32582, 32741, 4 }, { 32678, 32763, 7 }, { 32611, 32772, 7 }, { 32537, 32813, 7 }, // Port Hope
		{ 32893, 32013, 7 }, { 32975, 32039, 7 }, { 32944, 32080, 7 }, { 32916, 32066, 11 }, { 32902, 32119, 5 }, // Venore
		{ 32296, 31776, 7 }, { 32303, 31814, 6 }, { 32320, 31751, 0 }, { 32392, 31806, 7 }, { 32333, 31844, 7 }, // Carlin
		{ 32809, 31185, 8 }, { 32749, 31192, 7 }, { 32739, 31187, 7 }, { 32825, 31269, 6 }, { 32786, 31225, 6 }, // Yalahar
		{ 32578, 31984, 9 }, { 32648, 31911, 3 }, { 32636, 31926, 4 }, { 32630, 31914, 2 }, { 32629, 31889, 8 }, // Kazordoon
		{ 32256, 31081, 6 }, { 32199, 31159, 7 }, { 32245, 31191, 7 }, { 32324, 31103, 7 }, { 32221, 31097, 7 }, // Svargrond
		{ 32194, 32469, 7 }, { 32135, 32430, 7 }, { 32199, 32359, 7 }, { 32211, 32411, 7 }, { 32161, 32383, 7 }, // Fibula
		{ 33314, 31950, 7 }, { 33267, 32040, 7 }, { 33328, 32026, 7 }, { 33359, 32026, 7 }, { 33359, 31974, 7 }, // Cormaya
	};
	struct SpGroup {
		const char* name;
		uint32_t townId;
	};
	// Fibula is walked to from Thais, Cormaya reached from Edron with Captain Seahorse (cake leg 2156, back 2157).
	const SpGroup kSpGroup[SP_GROUPS] = { { "Ab'Dendriel", 5 }, { "Ankrahmun", 10 }, { "Darashia", 13 }, { "Edron", 11 }, { "Liberty Bay", 14 },
		                                  { "Thais", 8 }, { "Port Hope", 15 }, { "Venore", 9 }, { "Carlin", 6 }, { "Yalahar", 17 },
		                                  { "Kazordoon", 7 }, { "Svargrond", 16 }, { "Fibula", 8 }, { "Cormaya", 11 } };
	constexpr int32_t SP_CORMAYA = 13;
	const std::array<botevent::Site, SP_GROUPS> kSpSite = [] {
		std::array<botevent::Site, SP_GROUPS> a {};
		for (int32_t g = 0; g < SP_GROUPS; ++g) {
			auto &s = a[static_cast<size_t>(g)];
			s.name = kSpGroup[g].name;
			s.townId = kSpGroup[g].townId;
			int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = 0, y1 = 0, z0 = 15, z1 = 0;
			for (int32_t i = g * 5; i < g * 5 + 5; ++i) {
				x0 = std::min(x0, kNest[i].x);
				y0 = std::min(y0, kNest[i].y);
				x1 = std::max(x1, kNest[i].x);
				y1 = std::max(y1, kNest[i].y);
				z0 = std::min(z0, kNest[i].z);
				z1 = std::max(z1, kNest[i].z);
			}
			s.region = { x0 - 40, y0 - 40, x1 + 40, y1 + 40, std::max(0, z0 - 2), std::min(15, z1 + 2) };
			// stand: the group's first street-level nest (the walk from the temple; the rest are walked to in perform)
			s.stand = kNest[g * 5];
			for (int32_t i = g * 5; i < g * 5 + 5; ++i) {
				if (kNest[i].z == 7) {
					s.stand = kNest[i];
					break;
				}
			}
			s.arriveRadius = 4;
		}
		auto &cor = a[SP_CORMAYA];
		cor.legScriptId = 2156; // Edron -> Captain Seahorse 'cormaya' -> Cormaya (the cake leg)
		cor.backScriptId = 2157; // Pemaret 'edron'
		cor.home = { 33202, 31807, 7 };
		cor.region = { 33240, 31920, 33400, 32110, 5, 8 };
		return a;
	}();
	constexpr botevent::Pt kSpCormayaBackStart { 33305, 32066, 7 }; // first row of leg 2157 (the tower edge)

	// ---- Tibia Anniversary: anniversary.lua (the sewing table, SPOTS = the official piñata map) --------------------
	constexpr uint16_t kRagId = 24415, kSewingTable = 24414;
	const Position kSewingPos(32300, 32261, 7);
	constexpr int32_t AN_SPOTS = 73;
	const botevent::Pt kPinataSpot[AN_SPOTS] = {
		{ 32276, 32280, 7 }, { 32240, 32277, 7 }, { 32264, 32306, 7 }, { 32263, 32325, 7 }, { 32238, 32332, 7 }, { 32236, 32345, 7 }, { 32267, 32353, 7 },
		{ 32248, 32366, 7 }, { 32271, 32377, 7 }, { 32286, 32411, 7 }, { 32319, 32402, 7 }, { 32333, 32383, 7 }, { 32361, 32385, 7 }, { 32321, 32411, 7 },
		{ 32349, 32411, 7 }, { 32373, 32422, 7 }, { 32386, 32406, 7 }, { 32393, 32391, 7 }, { 32383, 32373, 7 }, { 32417, 32371, 7 }, { 32429, 32394, 7 },
		{ 32302, 32378, 7 }, { 32292, 32358, 7 }, { 32328, 32353, 7 }, { 32368, 32346, 7 }, { 32393, 32344, 7 }, { 32445, 32334, 7 }, { 32417, 32336, 7 },
		{ 32390, 32324, 7 }, { 32360, 32316, 7 }, { 32353, 32332, 7 }, { 32328, 32341, 7 }, { 32333, 32315, 7 }, { 32300, 32326, 7 }, { 32445, 32290, 7 },
		{ 32468, 32272, 7 }, { 32487, 32251, 7 }, { 32505, 32237, 7 }, { 32479, 32217, 7 }, { 32465, 32200, 7 }, { 32454, 32188, 7 }, { 32453, 32158, 7 },
		{ 32481, 32174, 7 }, { 32503, 32194, 7 }, { 32515, 32181, 7 }, { 32498, 32142, 7 }, { 32517, 32141, 7 }, { 32518, 32106, 7 }, { 32529, 32088, 6 },
		{ 32481, 32110, 7 }, { 32467, 32107, 7 }, { 32430, 32136, 7 }, { 32439, 32114, 7 }, { 32424, 32100, 7 }, { 32400, 32106, 7 }, { 32373, 32107, 7 },
		{ 32384, 32119, 7 }, { 32340, 32117, 7 }, { 32293, 32115, 7 }, { 32261, 32117, 7 }, { 32243, 32113, 7 }, { 32232, 32124, 7 }, { 32224, 32114, 7 },
		{ 32277, 32139, 7 }, { 32269, 32156, 7 }, { 32296, 32170, 7 }, { 32313, 32133, 7 }, { 32322, 32157, 7 }, { 32345, 32154, 7 }, { 32418, 32355, 7 },
		{ 32292, 32277, 7 }, { 32389, 32302, 7 }, { 32413, 32272, 7 },
	};
	constexpr int32_t AN_PINATA_CROWD = 4; // bots per piñata before a bot picks another (own default; 10000 hp, no attacks)
	const botevent::Site kAnPinataSite { "Thais party time", TOWN_THAIS, { 32204, 32068, 32549, 32442, 6, 8 }, 0, { 32345, 32260, 7 }, 8, 0, {} };
	const botevent::Site kAnTableSite { "Thais sewing table", TOWN_THAIS, { 32270, 32230, 32330, 32290, 7, 7 }, 0, { 32300, 32263, 7 }, 3, 0, {} };

	// ---- Bewitched: bewitched.lua (the cauldron z12, the raid room z13; the official Bewitched quest details) -------------
	constexpr uint16_t kCauldronEdge = 12302;
	const Position kCauldronPos(32731, 31934, 12);
	const botevent::Box kBewRaidBox { 32716, 31936, 32750, 31967, 13, 13 };
	const botevent::Box kBewRoomBox { 32716, 31920, 32750, 31935, 12, 12 }; // the cauldron room (the altars, Minzy south-east)
	constexpr int32_t BEW_RAID_LEVEL = 80; // own default: Bane Bringers in packs of 20-35, the Bane Lord 3000 hp
	// Legs 2193 / 2194: Venore <-> the cauldron (the swamp above defeats a free planner walk: live `/cavebot route`
	// NO PATH over the swamp, and the z8 cave leg past its chunk aim). The region is underground only, so a bot
	// stopped on the swamp leg takes the leg again.
	const botevent::Site kBewSite { "Witches' cauldron (Green Claw Swamp)", 9, { 32690, 31925, 32760, 31995, 8, 13 }, 2193, { 32731, 31937, 12 }, 3, 2194, {} };

	// ---- Annual Autumn Vintage: autumn_vintage.lua (Emilie, the cellar, the vat) --------------------------------
	constexpr uint16_t kBunchId = 12252, kSugarId = 12275, kMouldId = 7818, kBucketId = 2873;
	constexpr uint16_t kVatRough = 12253, kVatSmooth = 12258;
	const Position kEmiliePos(32358, 32183, 7), kGruffyPos(32569, 31566, 8), kCellarArrival(32570, 31570, 8), kThaisArrival(32359, 32184, 7);
	const botevent::Box kCellarBox { 32563, 31556, 32602, 31594, 8, 8 };
	const botevent::Box kVatBox { 32572, 31565, 32593, 31585, 8, 8 };
	const botevent::Box kSugarBox { 32596, 31567, 32601, 31578, 8, 8 };
	const botevent::Site kAvEmilieSite { "Emilie (Thais north gate)", TOWN_THAIS, { 32320, 32150, 32400, 32220, 6, 8 }, 0, { 32358, 32185, 7 }, 3, 0, {} };
	const botevent::Site kAvCellarSite { "Winterberry cellar", TOWN_THAIS, { 32563, 31556, 32602, 31594, 8, 8 }, 0, { 32570, 31570, 8 }, 4, 0, {} };

	// ---- The Colours of Magic: colours_of_magic.lua (the fans' tiles, the powders) -----------------------------
	constexpr uint16_t kEnvelopeId = 12204;
	constexpr uint16_t kFullPowder[3] = { 12226, 12227, 12228 }; // red, yellow, blue
	constexpr uint16_t kUsedPowder[3] = { 12206, 12207, 12208 };
	struct CmFan {
		const char* npc; // lower-case name
		botevent::Site site;
	};
	const CmFan kCmFan[3] = {
		{ "paulette", { "Paulette (Thais)", TOWN_THAIS, { 32360, 32180, 32440, 32250, 6, 8 }, 0, { 32399, 32217, 7 }, 4, 0, {} } },
		{ "friedolin", { "Friedolin (Carlin)", TOWN_CARLIN, { 32300, 31760, 32380, 31830, 6, 8 }, 0, { 32342, 31796, 7 }, 4, 0, {} } },
		{ "nathaniel", { "Nathaniel (Venore)", 9, { 32910, 32010, 32990, 32090, 5, 8 }, 0, { 32953, 32056, 6 }, 4, 0, {} } },
	};
	const Position kCmFanPos[3] = { Position(32399, 32215, 7), Position(32342, 31794, 7), Position(32953, 32054, 6) };

	// ---- Demon's Lullaby: demons_lullaby.lua (the Demon Mother in the Jakundaf Desert, the infant) --------------
	constexpr uint16_t kInfantAwake = 12178, kInfantGreedy = 12179, kInfantSleeping = 12180, kInfantPleased = 12181, kInfantKiss = 12182;
	const Position kMotherPos(32633, 32121, 7);
	// Legs 2195 / 2196: Thais <-> the Demon Mother (a free walk from Kazordoon or Thais finds no way: smoke run, 10 of 10 stuck).
	const botevent::Site kDlSite { "Demon Mother (Jakundaf Desert)", TOWN_THAIS, { 32590, 32080, 32680, 32160, 6, 8 }, 2195, { 32633, 32124, 7 }, 4, 2196, {} };
	// the far wishes (demons_lullaby.lua WISHES / PLACES): where a bot takes its infant. Several sites per wish where
	// one may fail (a crowd, a spawn a low bot can't face); a site three runs gave up on is skipped by everybody
	// (CAL_BAD_AFTER, like the Spring nests). Stands and legs from live `/cavebot route ... wide` probes (2026-12-23):
	// Ab'Dendriel temple -> its fireflies 1-6 tiles; Thais temple -> beside the tavern casks 146 tiles, the east farm
	// 106 tiles; Venore temple -> Captain Fearless' deck 62 tiles; the Demon Mother -> the cave under the desert (z11,
	// lava + fire devils) 214 tiles; the Vega landing -> Santa's house 89 tiles; Kazordoon -> the throne room door,
	// then the planner's door tier; the dragons by hunt legs (30 / 1434 / 301), whose patrol the bot walks.
	enum class DlPlace : uint8_t { NONE, LAVA, SHIP, DRACONIA, SANTA, SNOW };
	struct DlWishSite {
		const char* wish; // demons_lullaby.lua key
		botevent::Site site;
		int32_t minLevel; // own default: the creatures round the site
		DlPlace place;
		std::array<const char*, 2> names; // creature names (lower case)
		std::array<uint16_t, 4> items; // map items (any of)
		uint32_t patrolHunt; // a hunt whose patrol rows the bot walks to find the creature (0 = round the stand)
	};
	// Box helpers for the wish places (demons_lullaby.lua VENORE_SHIPS / DRACONIA / SANTA_HOUSE).
	const botevent::Box kDlShipBox { 32897, 32008, 32967, 32027, 5, 6 };
	const botevent::Box kDlDraconiaBox { 32765, 31547, 32835, 31625, 0, 15 };
	const botevent::Box kDlSantaBox { 31943, 31705, 31955, 31717, 6, 7 };
	const std::array<DlWishSite, 13> kDlWish { {
		{ "firefly", { "Ab'Dendriel temple (fireflies)", 5, { 32700, 31600, 32770, 31670, 6, 8 }, 0, { 32732, 31634, 7 }, 4, 0, {} }, 8, DlPlace::NONE, {}, { 6490, 6493, 6494, 6497 }, 0 },
		{ "beer", { "Thais tavern (beer casks)", TOWN_THAIS, { 32290, 32190, 32330, 32225, 6, 7 }, 0, { 32310, 32205, 7 }, 2, 0, {} }, 8, DlPlace::NONE, {}, { 2520, 0, 0, 0 }, 0 },
		{ "wheat", { "Thais east farm (ripe wheat)", TOWN_THAIS, { 32395, 32215, 32470, 32275, 7, 7 }, 0, { 32424, 32240, 7 }, 3, 0, {} }, 8, DlPlace::NONE, {}, { 3653, 0, 0, 0 }, 0 },
		{ "ship", { "Venore harbour (the ship)", 9, { 32885, 31995, 32975, 32040, 5, 7 }, 0, { 32957, 32023, 6 }, 3, 0, {} }, 8, DlPlace::SHIP, {}, {}, 0 },
		{ "emperor", { "Kazordoon throne room (Emperor Kruzak)", 7, { 32585, 31905, 32640, 31955, 3, 3 }, 0, { 32625, 31926, 3 }, 3, 0, { 32649, 31925, 11 } }, 8, DlPlace::NONE, { "emperor kruzak", nullptr }, {}, 0 },
		// the lava of z10 east of the cave (the z11 lava west of the cave stand is a separate cave, run 2 gave it up)
		{ "lava", { "Under the Jakundaf Desert (lava)", TOWN_THAIS, { 32570, 32060, 32700, 32160, 7, 12 }, 2195, { 32687, 32084, 10 }, 3, 2196, {} }, 30, DlPlace::LAVA, {}, {}, 0 },
		// the fire devils of z8 under the Demon Mother (z11 west of the cave stand is a separate cave): from the cave
		// up two ropes and a ladder (route probe: 290 tiles from the Demon Mother, 0 failed legs)
		{ "kissdevil", { "Under the Jakundaf Desert (fire devils)", TOWN_THAIS, { 32570, 32060, 32690, 32160, 7, 12 }, 2195, { 32628, 32136, 8 }, 3, 2196, {} }, 30, DlPlace::NONE, { "fire devil", nullptr }, {}, 0 },
		{ "santa", { "Vega (Santa's house)", TOWN_CARLIN, { 31925, 31675, 32035, 31725, 6, 7 }, 2197, { 31949, 31711, 6 }, 2, 2198, { 32341, 31782, 7 } }, 8, DlPlace::SANTA, {}, {}, 0 },
		{ "snow", { "Svargrond (snow)", 16, { 32170, 31100, 32260, 31180, 7, 7 }, 0, { 32212, 31140, 7 }, 3, 0, {} }, 8, DlPlace::SNOW, {}, {}, 0 },
		{ "snow", { "Vega (snow)", TOWN_CARLIN, { 31925, 31675, 32035, 31725, 6, 7 }, 2197, { 32020, 31692, 7 }, 2, 2198, { 32341, 31782, 7 } }, 8, DlPlace::SNOW, {}, {}, 0 },
		{ "kissdragon", { "Kazordoon mountain (dragons)", 7, { 32600, 31840, 32710, 31935, 4, 8 }, 30, { 32642, 31903, 7 }, 3, 0, { 32649, 31925, 11 } }, 60, DlPlace::NONE, { "dragon", "dragon hatchling" }, {}, 30 },
		{ "kissdragon", { "Darashia dragon lair", TOWN_DARASHIA, { 33195, 32200, 33300, 32320, 7, 11 }, 1434, { 33259, 32275, 9 }, 3, 0, { 33213, 32454, 1 } }, 60, DlPlace::NONE, { "dragon", "dragon hatchling" }, {}, 1434 },
		{ "sheep", { "Liberty Bay countryside (black sheep)", TOWN_LIBERTY, { 32420, 32735, 32485, 32795, 6, 8 }, 0, { 32452, 32766, 7 }, 4, 0, {} }, 8, DlPlace::NONE, { "black sheep", nullptr }, {}, 0 },
	} };
	constexpr uint8_t DL_SITE_MOTHER = 0, DL_SITE_HERE = 250; // run.site: 0 the Demon Mother, 1..N kDlWish[N-1], 250 where the bot stands
	constexpr int64_t DL_SEARCH_MS = 240000; // a wish site with no target found in 4 min is given up (own default)
	constexpr int64_t DL_KISS_REQ_MS = 20000; // a kiss request is fresh this long (refreshed every tick by the kisser)
	constexpr int64_t DL_KISS_WAIT_MS = 600000; // a kisser waits this long for a helper's infant (own default)
	constexpr int64_t DL_DROP_MAX_MS = 45000; // a helper takes its infant back after this at the latest
	constexpr int64_t DL_FAR_BUDGET_SEC = 1800;
	constexpr int32_t DL_CHAIN_MAX = 16;
	constexpr int64_t DL_SLEEP_WAIT_SEC = 600; // a sleep this short is waited out by a bot that joined (own default)
	constexpr int64_t DL_CONTINUE_MAX_WAIT_MS = 1800000; // a continuation not started by then (the bot never idle) is dropped // runs that follow one another without a join roll (own default) // the least budget of a run to a far wish site (trip + search + trip back)

	struct CalWorld {
		int64_t nextMs = 0;
		std::array<botcompat::EventView, 6> view {}; // spring, anniversary, bewitched, vintage, colours, lullaby (the scheduler)
		std::array<bool, 6> viewWas {};
		// spring
		std::array<bool, SP_NESTS> spOnMap {};
		std::array<uint8_t, SP_NESTS> spBad {}; // bots that gave a nest up (CAL_BAD_AFTER = skipped by all)
		int32_t spNests = 0;
		// anniversary
		int32_t anRags = 0, anParties = 0;
		int64_t anPartyUntil = 0;
		bool anTable = false;
		std::array<uint32_t, AN_SPOTS> anPinata {};
		int32_t anPinatas = 0;
		// bewitched
		int32_t bwPhase = 0, bwIng = 0, bwGot = 0, bwResult = -1;
		Position bwEdge {}, bwEdgeFront {};
		int32_t bwRaid = 0;
		std::vector<uint32_t> bwRaiders;
		// vintage
		int32_t avLoads = 0, avBerries = 0, avResult = 0, avNeedLeft = 0;
		Vat avVat = Vat::UNKNOWN;
		VatNeed avNeed = VatNeed::NONE;
		bool avMirror = false;
		std::vector<Position> avTiles, avMoulds, avHeaps, avFountains;
		std::vector<uint8_t> avStage; // 0 rough .. 5 smooth, refreshed every 1 s while bots tread
		int64_t avScanMs = 0;
		int32_t avSmooth = 0;
		std::vector<uint32_t> avPests;
		// colours
		std::array<int32_t, 3> cmVotes {};
		std::array<uint32_t, 3> cmFan {};
		// lullaby
		uint32_t dlMother = 0;
		int32_t dlReturned = 0;
		std::array<uint8_t, 13> dlBad {}; // runs that gave a wish site up (CAL_BAD_AFTER = skipped by all)
		std::unordered_map<uint32_t, std::pair<Position, int64_t>> dlKiss; // kisser guid -> where it waits, last refresh (ms)
		std::unordered_map<uint32_t, int32_t> dlChain; // bot guid -> Lullaby runs chained since its last join roll
		std::unordered_map<uint32_t, int64_t> dlContinue; // bot guid -> when its next Lullaby run starts (ms)
		// closed-loop counters per event (60 s line, /cavebot event status)
		std::array<std::map<std::string, uint64_t>, 7> cnt;
		std::unordered_map<uint64_t, int64_t> hauled; // guid << 8 | event -> last haul
	};
	CalWorld s_cal;

	inline uint64_t& calCnt(EventId e, const char* k) {
		return s_cal.cnt[calSlot(e)][k];
	}
	std::string calCntStr(EventId e) {
		std::string out;
		for (const auto &[k, v] : s_cal.cnt[calSlot(e)]) {
			out += fmt::format(" {}={}", k, v);
		}
		return out.empty() ? std::string(" -") : out;
	}

	// A KV value stored as a Lua table: its numbers and strings.
	struct CalRec {
		bool found = false;
		std::map<std::string, double> num;
		std::map<std::string, std::string> str;
		double n(const char* k, double def = 0.0) const {
			const auto it = num.find(k);
			return it != num.end() ? it->second : def;
		}
		std::string s(const char* k) const {
			const auto it = str.find(k);
			return it != str.end() ? it->second : std::string();
		}
	};
	CalRec calRecOf(const std::optional<ValueWrapper> &v) {
		CalRec r;
		if (!v || !std::holds_alternative<MapType>(v->getVariant())) {
			return r;
		}
		r.found = true;
		for (const auto &[k, w] : std::get<MapType>(v->getVariant())) {
			if (!w) {
				continue;
			}
			if (std::holds_alternative<StringType>(w->getVariant())) {
				r.str[k] = w->get<StringType>();
			} else if (std::holds_alternative<BooleanType>(w->getVariant())) {
				r.num[k] = w->get<BooleanType>() ? 1.0 : 0.0;
			} else if (!std::holds_alternative<MapType>(w->getVariant())) {
				r.num[k] = w->getNumber();
			}
		}
		return r;
	}
	CalRec calWorldRec(const char* scope, const char* key = "world") {
		return calRecOf(g_kv().scoped(scope)->get(key));
	}
	// The player's record of an event (player KV <scope>/<key>), cached per guid for maxAgeMs (a missing key costs a
	// DB read on every get).
	struct CalPlayerCache {
		int64_t atMs = 0;
		CalRec rec;
	};
	std::unordered_map<uint64_t, CalPlayerCache> s_calPlayerRec;
	CalRec calPlayerRec(const std::shared_ptr<Player> &p, uint32_t guid, const char* scope, const char* key, int64_t maxAgeMs) {
		const uint64_t k = (static_cast<uint64_t>(guid) << 8) ^ (std::hash<std::string> {}(std::string(scope) + "/" + key) & 0xFF);
		auto &c = s_calPlayerRec[k];
		const int64_t now = OTSYS_TIME();
		if (p && (c.atMs == 0 || now - c.atMs >= maxAgeMs)) {
			c.rec = calRecOf(p->kv()->scoped(scope)->get(key));
			c.atMs = now;
		}
		return c.rec;
	}
	void calPlayerRecDirty(uint32_t guid) {
		std::erase_if(s_calPlayerRec, [guid](const auto &kv) { return (kv.first >> 8) == guid; });
	}

	std::shared_ptr<Item> calItemOn(const Position &pos, uint16_t id) {
		const auto tile = g_game().map.getTile(pos);
		if (!tile) {
			return nullptr;
		}
		if (const auto g = tile->getGround(); g && g->getID() == id) {
			return g;
		}
		if (const auto* items = tile->getItemList()) {
			for (const auto &it : *items) {
				if (it && it->getID() == id) {
					return it;
				}
			}
		}
		return nullptr;
	}
	std::shared_ptr<Item> calItemOnRange(const Position &pos, uint16_t lo, uint16_t hi) {
		const auto tile = g_game().map.getTile(pos);
		if (!tile) {
			return nullptr;
		}
		if (const auto* items = tile->getItemList()) {
			for (const auto &it : *items) {
				if (it && it->getID() >= lo && it->getID() <= hi) {
					return it;
				}
			}
		}
		return nullptr;
	}
	uint16_t calGroundId(const Position &pos) {
		const auto tile = g_game().map.getTile(pos);
		const auto g = tile ? tile->getGround() : nullptr;
		return g ? g->getID() : 0;
	}
	// A tile a character can stand on (ground, nothing blocking, no creature unless it is `self`).
	bool calStandable(const Position &p, const std::shared_ptr<Creature> &self) {
		const auto tile = g_game().map.getTile(p);
		if (!tile || !tile->getGround() || tile->hasFlag(TILESTATE_BLOCKSOLID) || tile->hasFlag(TILESTATE_FLOORCHANGE)) {
			return false;
		}
		const auto top = tile->getTopCreature();
		return !top || top == self;
	}
	std::shared_ptr<Npc> calNpc(const Position &around, const char* lowerName, int32_t r) {
		for (const auto &n : Spectators().find<Npc>(around, false, r, r, r, r)) {
			if (const auto npc = n->getNpc(); npc && lower(npc->getName()) == lowerName) {
				return npc;
			}
		}
		return nullptr;
	}
	bool calRealPlayer(const std::shared_ptr<Player> &p) {
		return p && !p->isRemoved() && !p->isBotPlayer() && !p->isAccessPlayer() && !p->isInGhostMode();
	}
	void calFace(const std::shared_ptr<Player> &player, const Position &here, const Position &to) {
		if (to != here && to.z == here.z) {
			const auto dir = getDirectionTo(here, to, false);
			if (player->getDirection() != dir) {
				botTurn(player, dir);
			}
		}
	}
	void calStopWalk(const std::shared_ptr<Player> &player) {
		player->stopEventWalk(); // an item use is made standing (the walk's next step would leave the reach)
	}
	// Use a map item (a nest, a sugar heap) from where the player stands.
	bool calUseMap(const std::shared_ptr<Player> &player, const Position &pos, const std::shared_ptr<Item> &item) {
		const auto tile = g_game().map.getTile(pos);
		if (!tile || !item) {
			return false;
		}
		calStopWalk(player);
		calFace(player, player->getPosition(), pos);
		return g_actions().useItem(player, pos, static_cast<uint8_t>(std::clamp(tile->getThingIndex(item), 0, 255)), item, false);
	}
	// Use a carried item plainly (an envelope, a powder on yourself, the infant).
	bool calUseCarried(const std::shared_ptr<Player> &player, const std::shared_ptr<Item> &item) {
		if (!item) {
			return false;
		}
		Position fromPos;
		uint8_t fromStack = 0;
		g_game().internalGetPosition(item, fromPos, fromStack);
		return g_actions().useItem(player, fromPos, fromStack, item, false);
	}
	// Use a carried item on a map thing / a creature / another carried item.
	constexpr uint8_t CAL_USE_CID = 14; // the container id a bot opens a nested bag under (bot_trade uses 15)
	bool calUseWith(const std::shared_ptr<Player> &player, const std::shared_ptr<Item> &tool, const Position &toPos, const std::shared_ptr<Item> &onItem,
	                const std::shared_ptr<Creature> &onCreature) {
		if (!tool) {
			return false;
		}
		Position fromPos;
		uint8_t fromStack = 0;
		g_game().internalGetPosition(tool, fromPos, fromStack);
		int32_t sp = 0;
		Position to = toPos;
		if (to.x != 0xFFFF) {
			if (const auto tile = g_game().map.getTile(toPos)) {
				sp = onCreature ? tile->getThingIndex(onCreature) : (onItem ? tile->getThingIndex(onItem) : 0);
			}
			calFace(player, player->getPosition(), toPos);
		} else if (onItem) {
			// a carried target: its own inventory / container position (Position(0xFFFF, cid | 0x40, index)). A bag the
			// bot never opened has no container id (the core would resolve no target: a plain use), so it opens it
			// first, as a player does (worms in a fishing bag).
			if (const auto bag = std::dynamic_pointer_cast<Container>(onItem->getParent()); bag && player->getContainerID(bag) < 0) {
				player->addContainer(CAL_USE_CID, bag);
			}
			uint8_t st = 0;
			g_game().internalGetPosition(onItem, to, st);
			sp = st;
		}
		calStopWalk(player);
		return g_actions().useItemEx(player, fromPos, to, static_cast<uint8_t>(std::clamp(sp, 0, 255)), tool, false, onCreature);
	}
	// A map item used on a carried item (Bewitched: the cauldron's edge on the ingredient).
	bool calUseMapOn(const std::shared_ptr<Player> &player, const Position &mapPos, const std::shared_ptr<Item> &mapItem, const std::shared_ptr<Item> &carried) {
		if (!mapItem || !carried) {
			return false;
		}
		if (const auto bag = std::dynamic_pointer_cast<Container>(carried->getParent()); bag && player->getContainerID(bag) < 0) {
			player->addContainer(CAL_USE_CID, bag); // as calUseWith
		}
		Position toPos;
		uint8_t toStack = 0;
		g_game().internalGetPosition(carried, toPos, toStack);
		calStopWalk(player);
		calFace(player, player->getPosition(), mapPos);
		return g_actions().useItemEx(player, mapPos, toPos, toStack, mapItem, false);
	}
	// The haul / the bought tools (see the block comment). Stackables in stacks of 100.
	int32_t calGive(const std::shared_ptr<Player> &player, uint16_t id, int32_t n, uint16_t subType = 0) {
		int32_t given = 0;
		const bool stack = Item::items[id].stackable;
		while (given < n) {
			const int32_t c = stack ? std::min(100, n - given) : 1;
			auto item = Item::CreateItem(id, stack ? static_cast<uint16_t>(c) : subType);
			if (!item || g_game().internalPlayerAddItem(player, item, false) != RETURNVALUE_NOERROR) {
				break;
			}
			given += c;
		}
		return given;
	}
	bool calHaulDue(uint32_t guid, EventId e, int64_t now) {
		const auto it = s_cal.hauled.find((static_cast<uint64_t>(guid) << 8) | static_cast<uint8_t>(e));
		return it == s_cal.hauled.end() || now - it->second >= CAL_HAUL_COOLDOWN_MS;
	}
	void calHaulMark(uint32_t guid, EventId e, int64_t now) {
		s_cal.hauled[(static_cast<uint64_t>(guid) << 8) | static_cast<uint8_t>(e)] = now;
	}
	int32_t calCarried(const std::shared_ptr<Player> &p, uint16_t id, int32_t sub = -1) {
		return p ? static_cast<int32_t>(static_cast<const Cylinder*>(p.get())->getItemTypeCount(id, sub)) : 0;
	}
	bool calInBox(const botevent::Box &b, const Position &p) {
		return b.contains(toPt(p));
	}
	int32_t calOcc(int32_t i) {
		return static_cast<int32_t>(s_cal.view[static_cast<size_t>(i)].start);
	}
} // namespace

bool BotEngine::eventCalActive(EventId ev) const {
	const bool forced = s_ev.forcedUntil[evIdx(ev)] > OTSYS_TIME();
	const int64_t nowTs = static_cast<int64_t>(std::time(nullptr));
	switch (ev) {
		case EventId::SPRING_NESTS:
			return (s_cal.view[0].active || forced) && s_cal.spNests > 0;
		case EventId::ANNI_PINATA:
			return (s_cal.view[1].active || forced) && (s_cal.anPartyUntil > nowTs || forced) && s_cal.anPinatas > 0;
		case EventId::ANNI_RAGS:
			return (s_cal.view[1].active || forced) && s_cal.anTable && s_cal.anPartyUntil <= nowTs;
		case EventId::BEW_CAULDRON:
			return (s_cal.view[2].active || forced) && s_cal.bwResult == 0 && (s_cal.bwGot < 200 || s_cal.bwRaid > 0);
		case EventId::VINTAGE_CELLAR:
			return (s_cal.view[3].active || forced) && s_cal.avResult != 1;
		case EventId::COLOURS_TAG:
			return s_cal.view[4].active || forced;
		case EventId::LULLABY_INFANT:
			return (s_cal.view[5].active || forced) && s_cal.dlMother != 0;
		default:
			return false;
	}
}

// Every 5 s: the six windows, the world records, the map (nests, the table, piñatas, the cauldron's edge, the vat).
void BotEngine::eventCalWorldTick(int64_t nowMs) {
	if (nowMs < s_cal.nextMs) {
		// the vat while bots tread: every second
		if (s_cal.avVat == Vat::TREAD && !s_cal.avTiles.empty() && nowMs - s_cal.avScanMs >= 1000) {
			s_cal.avScanMs = nowMs;
			s_cal.avSmooth = 0;
			for (size_t i = 0; i < s_cal.avTiles.size(); ++i) {
				const uint16_t g = calGroundId(s_cal.avTiles[i]);
				s_cal.avStage[i] = g >= kVatRough && g <= kVatSmooth ? static_cast<uint8_t>(g - kVatRough) : 5;
				s_cal.avSmooth += s_cal.avStage[i] >= 5 ? 1 : 0;
			}
		}
		return;
	}
	s_cal.nextMs = nowMs + 5000;
	static const char* kIds[6] = { "spring_into_life", "anniversary", "bewitched", "autumn_vintage", "colours_of_magic", "demons_lullaby" };
	auto forced = [&](EventId e) {
		return s_ev.forcedUntil[evIdx(e)] > nowMs;
	};
	for (size_t i = 0; i < 6; ++i) {
		s_cal.view[i] = botcompat::eventView(kIds[i]);
	}
	const bool sp = s_cal.view[0].active || forced(EventId::SPRING_NESTS);
	const bool an = s_cal.view[1].active || forced(EventId::ANNI_PINATA) || forced(EventId::ANNI_RAGS);
	const bool bw = s_cal.view[2].active || forced(EventId::BEW_CAULDRON);
	const bool av = s_cal.view[3].active || forced(EventId::VINTAGE_CELLAR);
	const bool cm = s_cal.view[4].active || forced(EventId::COLOURS_TAG);
	const bool dl = s_cal.view[5].active || forced(EventId::LULLABY_INFANT);
	std::string changes;
	// Spring into Life: the nests the core placed (onActive creates them; a live GM start too).
	{
		const int32_t was = s_cal.spNests;
		s_cal.spNests = 0;
		for (int32_t i = 0; i < SP_NESTS; ++i) {
			s_cal.spOnMap[i] = sp && calItemOn(toPos(kNest[i]), kNestId) != nullptr;
			s_cal.spNests += s_cal.spOnMap[i] ? 1 : 0;
		}
		if (was != s_cal.spNests) {
			changes += fmt::format(" spring nests={}/{}", s_cal.spNests, SP_NESTS);
		}
	}
	// Anniversary: the world record, the table, the piñatas on their spots (speed 0: they never leave them).
	{
		const int32_t ragsWas = s_cal.anRags, upWas = s_cal.anPinatas;
		const int64_t partyWas = s_cal.anPartyUntil;
		if (an) {
			const auto w = calWorldRec("anniversary");
			const bool cur = w.found && static_cast<int64_t>(w.n("occ")) == s_cal.view[1].start;
			s_cal.anRags = cur ? static_cast<int32_t>(w.n("rags")) : 0;
			s_cal.anPartyUntil = cur ? static_cast<int64_t>(w.n("partyUntil")) : 0;
			s_cal.anParties = cur ? static_cast<int32_t>(w.n("parties")) : 0;
		} else {
			s_cal.anRags = 0;
			s_cal.anPartyUntil = 0;
		}
		s_cal.anTable = an && calItemOn(kSewingPos, kSewingTable) != nullptr;
		s_cal.anPinatas = 0;
		for (int32_t i = 0; i < AN_SPOTS; ++i) {
			uint32_t id = 0;
			if (an && s_cal.anPartyUntil > 0) {
				if (const auto tile = g_game().map.getTile(toPos(kPinataSpot[i]))) {
					if (const auto* cs = tile->getCreatures()) {
						for (const auto &c : *cs) {
							if (c && c->getMonster() && c->getHealth() > 0 && lower(c->getName()) == "pinata dragon") {
								id = c->getID();
								break;
							}
						}
					}
				}
			}
			s_cal.anPinata[i] = id;
			s_cal.anPinatas += id != 0 ? 1 : 0;
		}
		if (ragsWas != s_cal.anRags || partyWas != s_cal.anPartyUntil || (upWas == 0) != (s_cal.anPinatas == 0)) {
			changes += fmt::format(" anniversary rags={}/30 partyIn={}s parties={} table={} pinatas={}/{}", s_cal.anRags,
			                       s_cal.anPartyUntil ? s_cal.anPartyUntil - static_cast<int64_t>(std::time(nullptr)) : -1, s_cal.anParties, s_cal.anTable ? 1 : 0,
			                       s_cal.anPinatas, AN_SPOTS);
		}
	}
	// Bewitched: the world record (the phase's ingredient and count), the cauldron's edge, the raid under it.
	{
		const int32_t phaseWas = s_cal.bwPhase, gotWas = s_cal.bwGot, raidWas = s_cal.bwRaid, resWas = s_cal.bwResult;
		if (bw) {
			const auto w = calWorldRec("bewitched");
			const bool cur = w.found && static_cast<int64_t>(w.n("occ")) == s_cal.view[2].start;
			s_cal.bwPhase = cur ? static_cast<int32_t>(w.n("phase")) : 0;
			s_cal.bwIng = cur ? static_cast<int32_t>(w.n("ing")) : 0;
			s_cal.bwGot = cur ? static_cast<int32_t>(w.n("got")) : 0;
			s_cal.bwResult = cur ? static_cast<int32_t>(w.n("result")) : -1;
			if (s_cal.bwEdge.x == 0) {
				for (int32_t dx = -2; dx <= 2 && s_cal.bwEdge.x == 0; ++dx) {
					for (int32_t dy = -2; dy <= 2 && s_cal.bwEdge.x == 0; ++dy) {
						const Position p(kCauldronPos.x + dx, kCauldronPos.y + dy, kCauldronPos.z);
						if (calItemOn(p, kCauldronEdge)) {
							s_cal.bwEdge = p;
						}
					}
				}
				for (int32_t r = 1; r <= 2 && s_cal.bwEdge.x != 0 && s_cal.bwEdgeFront.x == 0; ++r) {
					for (int32_t dy = r; dy >= -r && s_cal.bwEdgeFront.x == 0; --dy) {
						for (int32_t dx = r; dx >= -r && s_cal.bwEdgeFront.x == 0; --dx) {
							const Position p(s_cal.bwEdge.x + dx, s_cal.bwEdge.y + dy, s_cal.bwEdge.z);
							if (std::max(std::abs(dx), std::abs(dy)) == 1 && calStandable(p, nullptr)) {
								s_cal.bwEdgeFront = p;
							}
						}
					}
				}
				botlog::debug("[EVENT] cal bewitched edge=({},{},{}) front=({},{},{})", s_cal.bwEdge.x, s_cal.bwEdge.y, s_cal.bwEdge.z, s_cal.bwEdgeFront.x,
				                s_cal.bwEdgeFront.y, s_cal.bwEdgeFront.z);
			}
			s_cal.bwRaiders.clear();
			for (const auto &m : Spectators().find<Monster>(Position(32733, 31951, 13), false, 18, 18, 16, 16)) {
				const auto n = lower(m->getName());
				if ((n == "bane bringer" || n == "bane lord") && m->getHealth() > 0 && kBewRaidBox.contains(toPt(m->getPosition()))) {
					s_cal.bwRaiders.push_back(m->getID());
				}
			}
			s_cal.bwRaid = static_cast<int32_t>(s_cal.bwRaiders.size());
		} else {
			s_cal.bwResult = -1;
			s_cal.bwRaid = 0;
		}
		if (phaseWas != s_cal.bwPhase || gotWas / 50 != s_cal.bwGot / 50 || (raidWas == 0) != (s_cal.bwRaid == 0) || resWas != s_cal.bwResult) {
			changes += fmt::format(" bewitched phase={} ing={} got={}/200 result={} raid={}", s_cal.bwPhase, s_cal.bwIng, s_cal.bwGot, s_cal.bwResult, s_cal.bwRaid);
		}
	}
	// Annual Autumn Vintage: the world record, the vat as the core mirrors it (KV autumn_vintage/vatbot), the cellar's
	// moulds, sugar heaps, fountains and vat tiles (scanned once), the Berrypests.
	{
		const Vat vatWas = s_cal.avVat;
		const VatNeed needWas = s_cal.avNeed;
		const int32_t loadsWas = s_cal.avLoads, berriesWas = s_cal.avBerries;
		if (av) {
			const auto w = calWorldRec("autumn_vintage");
			const bool cur = w.found && static_cast<int64_t>(w.n("occ")) == s_cal.view[3].start;
			s_cal.avLoads = cur ? static_cast<int32_t>(w.n("loads")) : 0;
			s_cal.avBerries = cur ? static_cast<int32_t>(w.n("berries")) : 0;
			s_cal.avResult = cur ? static_cast<int32_t>(w.n("result")) : 0;
			const auto m = calWorldRec("autumn_vintage", "vatbot");
			s_cal.avMirror = m.found;
			s_cal.avVat = m.found ? botevent::cal::vatFrom(m.s("phase")) : Vat::FILL;
			s_cal.avNeed = m.found ? botevent::cal::needFrom(m.s("need")) : VatNeed::NONE;
			s_cal.avNeedLeft = m.found ? static_cast<int32_t>(m.n("left")) : 0;
			if (s_cal.avTiles.empty()) {
				for (int32_t x = kCellarBox.x0; x <= kCellarBox.x1; ++x) {
					for (int32_t y = kCellarBox.y0; y <= kCellarBox.y1; ++y) {
						const Position p(x, y, 8);
						const uint16_t g = calGroundId(p);
						if (kVatBox.contains(toPt(p)) && g >= kVatRough && g <= kVatSmooth) {
							s_cal.avTiles.push_back(p);
						}
						if (calItemOn(p, kMouldId)) {
							s_cal.avMoulds.push_back(p);
						}
						if (kSugarBox.contains(toPt(p)) && calItemOnRange(p, 12262, 12274)) {
							s_cal.avHeaps.push_back(p);
						}
						if (calItemOn(p, 1923) || calItemOn(p, 1925)) {
							s_cal.avFountains.push_back(p);
						}
					}
				}
				s_cal.avStage.assign(s_cal.avTiles.size(), 5);
				botlog::debug("[EVENT] cal vintage cellar vatTiles={} moulds={} sugarHeaps={} fountains={}", s_cal.avTiles.size(), s_cal.avMoulds.size(),
				                s_cal.avHeaps.size(), s_cal.avFountains.size());
			}
			s_cal.avPests.clear();
			if (s_cal.avNeed == VatNeed::PESTS) {
				for (const auto &mo : Spectators().find<Monster>(Position(32582, 31575, 8), false, 12, 12, 12, 12)) {
					if (lower(mo->getName()) == "berrypest" && mo->getHealth() > 0) {
						s_cal.avPests.push_back(mo->getID());
					}
				}
			}
		} else {
			s_cal.avVat = Vat::UNKNOWN;
			s_cal.avNeed = VatNeed::NONE;
		}
		if (vatWas != s_cal.avVat || needWas != s_cal.avNeed || loadsWas != s_cal.avLoads || berriesWas / 25 != s_cal.avBerries / 25) {
			changes += fmt::format(" vintage vat={} need={} left={} berries={}/100 loads={}/40 mirror={}", botevent::cal::vatName(s_cal.avVat),
			                       botevent::cal::needName(s_cal.avNeed), s_cal.avNeedLeft, s_cal.avBerries, s_cal.avLoads, s_cal.avMirror ? 1 : 0);
		}
	}
	// The Colours of Magic: the votes, the fans on the map.
	{
		const auto votesWas = s_cal.cmVotes;
		if (cm) {
			const auto w = calWorldRec("colours_of_magic");
			const bool cur = w.found && static_cast<int64_t>(w.n("occ")) == s_cal.view[4].start;
			s_cal.cmVotes = { cur ? static_cast<int32_t>(w.n("orange")) : 0, cur ? static_cast<int32_t>(w.n("green")) : 0, cur ? static_cast<int32_t>(w.n("violet")) : 0 };
			for (size_t i = 0; i < 3; ++i) {
				const auto npc = calNpc(kCmFanPos[i], kCmFan[i].npc, 4);
				s_cal.cmFan[i] = npc ? npc->getID() : 0;
			}
		} else {
			s_cal.cmFan = {};
		}
		if (votesWas != s_cal.cmVotes) {
			changes += fmt::format(" colours votes orange={} green={} violet={} fans={}{}{}", s_cal.cmVotes[0], s_cal.cmVotes[1], s_cal.cmVotes[2], s_cal.cmFan[0] ? 1 : 0,
			                       s_cal.cmFan[1] ? 1 : 0, s_cal.cmFan[2] ? 1 : 0);
		}
	}
	// Demon's Lullaby: the Demon Mother on the map, the infants returned.
	{
		const uint32_t motherWas = s_cal.dlMother;
		const int32_t retWas = s_cal.dlReturned;
		if (dl) {
			const auto npc = calNpc(kMotherPos, "demon mother", 4);
			s_cal.dlMother = npc ? npc->getID() : 0;
			const auto w = calWorldRec("demons_lullaby");
			s_cal.dlReturned = w.found && static_cast<int64_t>(w.n("occ")) == s_cal.view[5].start ? static_cast<int32_t>(w.n("returned")) : 0;
		} else {
			s_cal.dlMother = 0;
		}
		if ((motherWas == 0) != (s_cal.dlMother == 0) || retWas != s_cal.dlReturned) {
			changes += fmt::format(" lullaby mother={} returned={}/500", s_cal.dlMother ? 1 : 0, s_cal.dlReturned);
		}
	}
	for (size_t i = 0; i < 6; ++i) {
		if (s_cal.viewWas[i] != s_cal.view[i].active) {
			changes += fmt::format(" {}={}", kIds[i], s_cal.view[i].active ? "on" : "off");
			s_cal.viewWas[i] = s_cal.view[i].active;
		}
	}
	if (!changes.empty()) {
		botlog::debug("[EVENT] cal world{}", changes);
	}
}

const botevent::Site* BotEngine::eventCalSite(const EventRun &run) const {
	switch (run.ev) {
		case EventId::SPRING_NESTS:
			return &kSpSite[std::min<size_t>(run.site, SP_GROUPS - 1)];
		case EventId::ANNI_PINATA:
			return &kAnPinataSite;
		case EventId::ANNI_RAGS:
			return &kAnTableSite;
		case EventId::BEW_CAULDRON:
			return &kBewSite;
		case EventId::VINTAGE_CELLAR:
			return run.site == 1 ? &kAvCellarSite : &kAvEmilieSite;
		case EventId::COLOURS_TAG:
			return &kCmFan[std::min<size_t>(run.site, 2)].site;
		case EventId::LULLABY_INFANT:
			if (run.site == DL_SITE_HERE) {
				return &run.calHere;
			}
			if (run.site >= 1 && run.site <= kDlWish.size()) {
				return &kDlWish[run.site - 1].site;
			}
			return &kDlSite;
		default:
			return nullptr;
	}
}

std::string BotEngine::eventCalWorldStr(EventId ev) const {
	const int64_t nowTs = static_cast<int64_t>(std::time(nullptr));
	switch (ev) {
		case EventId::SPRING_NESTS:
			return fmt::format("calendarActive={} nests={}/{}", s_cal.view[0].active ? 1 : 0, s_cal.spNests, SP_NESTS);
		case EventId::ANNI_PINATA:
		case EventId::ANNI_RAGS:
			return fmt::format("calendarActive={} rags={}/30 party={} partyLeft={}s parties={} table={} pinatas={}/{}", s_cal.view[1].active ? 1 : 0, s_cal.anRags,
			                   s_cal.anPartyUntil > nowTs ? 1 : 0, std::max<int64_t>(0, s_cal.anPartyUntil - nowTs), s_cal.anParties, s_cal.anTable ? 1 : 0,
			                   s_cal.anPinatas, AN_SPOTS);
		case EventId::BEW_CAULDRON:
			return fmt::format("calendarActive={} phase={} ing={} got={}/200 result={} raid={} edge=({},{},{})", s_cal.view[2].active ? 1 : 0, s_cal.bwPhase,
			                   s_cal.bwIng, s_cal.bwGot, s_cal.bwResult, s_cal.bwRaid, s_cal.bwEdge.x, s_cal.bwEdge.y, s_cal.bwEdge.z);
		case EventId::VINTAGE_CELLAR:
			return fmt::format("calendarActive={} vat={} need={} left={} berries={}/100 loads={}/40 result={} smooth={}/{} mirror={}", s_cal.view[3].active ? 1 : 0,
			                   botevent::cal::vatName(s_cal.avVat), botevent::cal::needName(s_cal.avNeed), s_cal.avNeedLeft, s_cal.avBerries, s_cal.avLoads,
			                   s_cal.avResult, s_cal.avSmooth, s_cal.avTiles.size(), s_cal.avMirror ? 1 : 0);
		case EventId::COLOURS_TAG:
			return fmt::format("calendarActive={} votes orange={} green={} violet={} fans={}{}{}", s_cal.view[4].active ? 1 : 0, s_cal.cmVotes[0], s_cal.cmVotes[1],
			                   s_cal.cmVotes[2], s_cal.cmFan[0] ? 1 : 0, s_cal.cmFan[1] ? 1 : 0, s_cal.cmFan[2] ? 1 : 0);
		case EventId::LULLABY_INFANT:
			return fmt::format("calendarActive={} mother={} returned={}/500", s_cal.view[5].active ? 1 : 0, s_cal.dlMother ? 1 : 0, s_cal.dlReturned);
		default:
			return "-";
	}
}

std::string BotEngine::eventCalLoopStr(EventId ev) const {
	return calCntStr(ev).substr(1);
}

std::string BotEngine::eventCalStatus() const {
	std::string out;
	for (auto e : { EventId::SPRING_NESTS, EventId::ANNI_PINATA, EventId::ANNI_RAGS, EventId::BEW_CAULDRON, EventId::VINTAGE_CELLAR, EventId::COLOURS_TAG,
	                EventId::LULLABY_INFANT }) {
		out += fmt::format("  {}: {} | {}\n", botevent::eventName(e), eventCalWorldStr(e), eventCalLoopStr(e));
	}
	return out;
}

// ---- join ---------------------------------------------------------------------------------------------------------

namespace {
	static_assert(std::tuple_size_v<decltype(kDlWish)> == std::tuple_size_v<decltype(CalWorld::dlBad)>);
	// Demon's Lullaby: the site for a far wish, -1 = none a bot of this level can reach (the wish waits). The bot's own
	// town first, then the nearest town (a rough trip estimate).
	int32_t dlPickWishSite(const BotState &bot, int32_t wish, int32_t level) {
		const char* key = botevent::cal::wishOf(wish).key;
		int32_t best = -1;
		int64_t bestCost = INT64_MAX;
		for (size_t i = 0; i < kDlWish.size(); ++i) {
			const auto &w = kDlWish[i];
			if (std::string_view(w.wish) != key || s_cal.dlBad[i] >= CAL_BAD_AFTER || level < w.minLevel) {
				continue;
			}
			const int64_t cost = (bot.townId == w.site.townId ? 0 : 1000000) + evCheb(bot.currentPos, toPos(w.site.stand));
			if (cost < bestCost) {
				bestCost = cost;
				best = static_cast<int32_t>(i);
			}
		}
		return best;
	}
	// A bot of another run waits for a kiss (its request refreshed within DL_KISS_REQ_MS).
	bool dlKissWanted(uint32_t notGuid, int64_t now) {
		for (const auto &[g, r] : s_cal.dlKiss) {
			if (g != notGuid && now - r.second < DL_KISS_REQ_MS) {
				return true;
			}
		}
		return false;
	}
	bool dlIsInfant(uint16_t id) {
		return id >= kInfantAwake && id <= kInfantKiss;
	}
	std::shared_ptr<Item> dlCarriedInfant(const std::shared_ptr<Player> &player) {
		std::shared_ptr<Item> infant;
		for (const uint16_t id : { kInfantAwake, kInfantGreedy, kInfantSleeping, kInfantPleased, kInfantKiss }) {
			infant = infant ? infant : g_game().findItemOfType(player, id, true, -1);
		}
		return infant;
	}
	// Spring into Life: the bot's nests (its town's groups) not used this occurrence and not given up by the world.
	std::vector<int32_t> spOpenNests(const CalRec &rec, uint32_t townId, int32_t occ, int32_t* groupOut) {
		const std::string found = rec.found && static_cast<int32_t>(rec.n("occ")) == occ ? rec.s("found") : std::string();
		std::vector<int32_t> out;
		for (int32_t g = 0; g < SP_GROUPS; ++g) {
			if (kSpGroup[g].townId != townId) {
				continue;
			}
			for (int32_t i = g * 5; i < g * 5 + 5; ++i) {
				if (s_cal.spOnMap[i] && !botevent::cal::nestFound(found, i) && s_cal.spBad[i] < CAL_BAD_AFTER) {
					out.push_back(i);
				}
			}
			if (!out.empty()) {
				if (groupOut) {
					*groupOut = g;
				}
				return out; // one group a run (Thais before Fibula, Edron before Cormaya)
			}
		}
		return out;
	}
} // namespace

bool BotEngine::eventCalJoinGate(BotState &bot, EventId ev, const std::shared_ptr<Player> &player, botevent::JoinIn &in, int32_t forceRoll) {
	if (isCalAwakeOnly(ev) && (bot.hibernated || !player)) {
		calCnt(ev, "joinAsleep")++;
		return false;
	}
	if (forceRoll <= 0 && in.roll > in.chancePct) {
		return true; // the roll says no anyway: no KV read
	}
	const int64_t now = OTSYS_TIME();
	const int64_t nowTs = static_cast<int64_t>(std::time(nullptr));
	bool full = false;
	switch (ev) {
		case EventId::SPRING_NESTS: {
			const auto &rec = calPlayerRec(player, bot.guid, "spring_into_life", "nests", 60000);
			full = spOpenNests(rec, bot.townId, calOcc(0), nullptr).empty();
			break;
		}
		case EventId::ANNI_RAGS:
			full = calCarried(player, kRagId) == 0 && !calHaulDue(bot.guid, ev, now);
			break;
		case EventId::BEW_CAULDRON:
			// a delivery this phase already (the haul) and no raid to fight
			full = s_cal.bwRaid == 0 && (!calHaulDue(bot.guid, ev, now) || botevent::cal::bewMissing(s_cal.bwGot, 200, s_cal.bwResult) == 0);
			break;
		case EventId::VINTAGE_CELLAR: {
			const auto &me = calPlayerRec(player, bot.guid, "autumn_vintage", "me", 60000);
			const bool dayLeft = !me.found || nowTs - static_cast<int64_t>(me.n("dayStart")) >= 22 * 3600 || me.n("dayCount") < 10;
			// a bot helps while it has berries for today, or the vat needs treading / its interruptions
			full = !dayLeft && s_cal.avVat != Vat::TREAD;
			break;
		}
		case EventId::COLOURS_TAG: {
			const auto &me = calPlayerRec(player, bot.guid, "colours_of_magic", "me", 60000);
			full = me.found && static_cast<int32_t>(me.n("joinedOcc")) == calOcc(4) && calOcc(4) != 0;
			break;
		}
		case EventId::LULLABY_INFANT: {
			const auto &b = calPlayerRec(player, bot.guid, "demons_lullaby", "baby", 60000);
			const bool cur = b.found && static_cast<int32_t>(b.n("occ")) == calOcc(5);
			const bool carried = player && (calCarried(player, kInfantAwake) + calCarried(player, kInfantGreedy) + calCarried(player, kInfantSleeping)
			                                + calCarried(player, kInfantPleased) + calCarried(player, kInfantKiss)) > 0;
			const auto st = botevent::cal::infantState(cur && b.n("got") != 0, cur && b.n("returned") != 0, carried, cur ? static_cast<int64_t>(b.n("sleepUntil")) : 0,
			                                           cur ? static_cast<int32_t>(b.n("wish")) : 0, cur ? static_cast<int32_t>(b.n("points")) : 0, nowTs);
			const int32_t wish = cur ? static_cast<int32_t>(b.n("wish")) : 0;
			full = !botevent::cal::infantWork(st, wish);
			// a far wish no site of this bot's level reaches waits (as on Global, no neglect timeout)
			if (!full && st == botevent::cal::Infant::WISH && botevent::cal::wishFar(botevent::cal::wishOf(wish).plan)
			    && dlPickWishSite(bot, wish, static_cast<int32_t>(bot.cachedLevel)) < 0) {
				full = true;
				calCnt(ev, "joinWishBlocked")++;
			}
			// a bot with nothing to do for its own infant comes to help a kisser (puts its infant down)
			if (full && carried && st != botevent::cal::Infant::RETURNED && dlKissWanted(bot.guid, now)) {
				full = false;
				calCnt(ev, "joinKissHelper")++;
			}
			break;
		}
		default:
			break;
	}
	if (full) {
		in.limitReached = true;
		calCnt(ev, "joinFull")++;
	}
	return true;
}

bool BotEngine::eventCalStart(BotState &bot, EventRun &run, bool force) {
	const auto player = bot.getPlayer();
	const int64_t now = OTSYS_TIME();
	auto tripTo = [&](const botevent::Site &s) {
		const int32_t tiles = evCheb(bot.currentPos, toPos(s.stand));
		const bool here = bot.townId == s.townId;
		return botevent::virtualEtaMs(here ? tiles : std::min(tiles, 300), here ? 0 : 1);
	};
	switch (run.ev) {
		case EventId::SPRING_NESTS: {
			int32_t g = -1;
			const auto &rec = calPlayerRec(player, bot.guid, "spring_into_life", "nests", 0);
			spOpenNests(rec, bot.townId, calOcc(0), &g);
			if (g < 0) {
				if (!force) {
					return false;
				}
				for (int32_t i = 0; i < SP_GROUPS && g < 0; ++i) {
					g = kSpGroup[i].townId == bot.townId ? i : g;
				}
			}
			run.site = static_cast<uint8_t>(g < 0 ? 5 : g); // forced with no group of its town: Thais
			break;
		}
		case EventId::VINTAGE_CELLAR:
			run.site = calInBox(kCellarBox, bot.currentPos) ? 1 : 0;
			break;
		case EventId::LULLABY_INFANT:
			if (!eventCalLullabyStart(bot, run, player)) {
				return false;
			}
			break;
		case EventId::COLOURS_TAG: {
			int32_t best = -1;
			int64_t bestEta = INT64_MAX;
			for (int32_t i = 0; i < 3; ++i) {
				if (kCmFan[i].site.townId == bot.townId) {
					best = i;
					break;
				}
				const int64_t eta = tripTo(kCmFan[i].site);
				if (eta < bestEta) {
					bestEta = eta;
					best = i;
				}
			}
			run.site = static_cast<uint8_t>(std::max(0, best));
			break;
		}
		default:
			run.site = 0;
			break;
	}
	const int32_t lo = std::max(30, static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_PERFORM_MIN_SEC)));
	const int32_t hi = std::max(lo, static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_PERFORM_MAX_SEC)));
	run.performUntilMs = now + uniform_random(lo, hi) * 1000LL; // the whole errand's budget, trip included (checked between jobs)
	if (run.ev == EventId::LULLABY_INFANT && run.site >= 1 && run.site <= kDlWish.size()) {
		// a wish across the map (a boat, a desert cave, a dragon lair): the trip alone can take 10 min
		run.performUntilMs = std::max<int64_t>(run.performUntilMs, now + DL_FAR_BUDGET_SEC * 1000LL);
	}
	calCnt(run.ev, "starts")++;
	const auto* s = eventCalSite(run);
	botlog::debug("[EVENT] cal start bot='{}' guid={} ev={} site='{}' town={} lvl={} budget={}s {}", bot.name, bot.guid, botevent::eventName(run.ev),
	                s ? s->name : "?", bot.townId, bot.cachedLevel, (run.performUntilMs - now) / 1000, eventCalWorldStr(run.ev));
	return true;
}

// ---- perform ------------------------------------------------------------------------------------------------------

void BotEngine::eventCalLeave(BotState &bot, EventRun &run, const char* why) {
	run.phase = Phase::LEAVE;
	run.lastAct = why;
	run.leaveTries = {};
	run.virtArriveMs = 0;
	run.calTalk.clear();
	run.calTalkIdx = 0;
	if (run.targetId != 0) {
		eventStopAttack(bot, bot.getPlayer());
		run.targetId = 0;
	}
	botlog::debug("[EVENT] leave bot='{}' guid={} ev={} reason={} sec={} jobs={} fails={} at=({},{},{})", bot.name, bot.guid, botevent::eventName(run.ev), why,
	                (OTSYS_TIME() - run.joinedMs) / 1000, run.calJobs, run.calFails, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
}

// One line of the dialog in run.calTalk each call (hi, then the NPC's keywords); false once it is over.
bool BotEngine::eventCalTalk(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, const std::shared_ptr<Npc> &npc) {
	if (run.calTalk.empty() || run.calTalkIdx >= run.calTalk.size()) {
		run.calTalk.clear();
		run.calTalkIdx = 0;
		return false;
	}
	if (!npc) {
		run.calTalk.clear();
		run.calTalkIdx = 0;
		return false;
	}
	const auto &line = run.calTalk[run.calTalkIdx];
	if (run.calTalkIdx == 0) {
		calFace(player, player->getPosition(), npc->getPosition());
		botSayLocal(player, line);
	} else {
		botSayToNpc(player, line);
	}
	run.calTalkIdx++;
	run.nextActMs = OTSYS_TIME() + uniform_random(1700, 2700);
	castLog(bot, fmt::format("EVENT: says '{}' to {}", line, npc->getName()));
	return true;
}

// Walk towards `goal` until within `dist` on its floor. True = there. A short same-floor gap is a direct walk, the
// rest a planner walk (the run's WALK leg; tickEventRun waits for it).
bool BotEngine::eventCalWalk(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, const Position &goal, int32_t dist) {
	const Position here = player->getPosition();
	if (goal.z == here.z && evCheb(goal, here) <= dist) {
		return true;
	}
	const int64_t now = OTSYS_TIME();
	if (goal.z == here.z && evCheb(goal, here) <= 14) {
		if (player->listWalkDir.empty() || now - run.calWalkMs > 2500) {
			run.calWalkMs = now;
			goTo(bot, goal, dist);
		}
		return false;
	}
	if (now - run.calWalkMs > 6000) {
		run.calWalkMs = now;
		eventWalkTo(bot, run, goal);
	}
	return false;
}

// =============================================================================================
// Crowded event spots: wait beside the way instead of giving the spot up
// =============================================================================================
// A creature the bot may pass (the server's walk-through rule, Player::wouldWalkthrough: on Expert PvP every player not
// in a PvP situation with it and not a red-fist tank, plus PZ / no-PvP tiles, protection level, Optional PvP) is no
// obstacle: the planner walks through it (Map::canWalkTo) and the probe skips it. What is left is somebody the server
// will NOT let the bot through: a PvP opponent, a red-fist tank, a monster, an NPC, and on classic worlds any player
// above protection level outside a PZ. A player there waits for the way to clear; so does the bot:
//   1. the bot stands still CROWD_STALL_MS on the way to its spot -> probeBotBlocker (the creature-blind path, first
//      creature on it it may not pass). A bot in the way gets the yield first (resolveBotBlock).
//   2. otherwise it waits on a tile BESIDE the way (crowdWaitTile: off the blind path, the most open tile within a few
//      steps, so it never camps a 1-wide passage a player wants through), re-probing every CROWD_PROBE_MS.
//   3. the way clears -> it walks on (`[CROWD] wait-end outcome=clear`); the job's own timer does not count the wait.
//      An event with other spots (a vat tile) takes another free one instead (REPICK). The job's waits are bounded
//      (CROWD_WAIT_MS); spent -> TIMEOUT, and the spot is given up as `blocked`, not `unreachable`.
namespace {
	constexpr int64_t CROWD_STALL_MS = 2500; // standing still this long on the way = look who is in the way
	constexpr int64_t CROWD_PROBE_MS = 3000; // re-look while waiting
	constexpr int64_t CROWD_WAIT_MS = 300000; // a job's waits in all (own default: 5 min, a player gives up about then)
	constexpr int32_t CROWD_WAIT_STEPS = 6; // the wait tile is at most this many steps away
	constexpr int32_t CROWD_OPEN_OK = 6; // open neighbours (of 8) for "not a passage"
	constexpr uint32_t CROWD_LOG_CAP = 40; // [CROWD] event lines per minute
	uint32_t s_crowdLogMin = 0;
	int64_t s_crowdLogWindow = 0;
	bool crowdLog() {
		const int64_t now = OTSYS_TIME();
		if (now - s_crowdLogWindow > 60000) {
			s_crowdLogWindow = now;
			s_crowdLogMin = 0;
		}
		return s_crowdLogMin++ < CROWD_LOG_CAP;
	}
	// a tile a character could ever stand on (the map, not the crowd)
	bool crowdOpenTile(const Position &p) {
		const auto tile = g_game().map.getTile(p);
		return tile && tile->getGround() && !tile->hasFlag(TILESTATE_BLOCKSOLID) && !tile->hasFlag(TILESTATE_FLOORCHANGE)
			&& !tile->hasFlag(TILESTATE_TELEPORT) && !tile->getHouse();
	}
	int32_t crowdOpenness(const Position &p) {
		int32_t n = 0;
		for (int32_t dx = -1; dx <= 1; ++dx) {
			for (int32_t dy = -1; dy <= 1; ++dy) {
				if ((dx || dy) && crowdOpenTile(Position(p.x + dx, p.y + dy, p.z))) {
					n++;
				}
			}
		}
		return n;
	}
}

Position BotEngine::crowdWaitTile(BotState &bot, const std::shared_ptr<Player> &player, const Position &goal, const BotBlockProbe &pr) {
	const Position here = player->getPosition();
	auto onWay = [&](const Position &p) {
		return p == pr.blockerPos || std::find(pr.path.begin(), pr.path.end(), p) != pr.path.end();
	};
	if (crowdOpenness(here) >= CROWD_OPEN_OK) {
		return here; // already beside the way in the open
	}
	// BFS over the map's open tiles, a few steps out; the most open free tile off the way, the nearer the better
	std::vector<std::pair<Position, int32_t>> q { { here, 0 } };
	std::unordered_set<uint64_t> seen { (static_cast<uint64_t>(here.x) << 16) | here.y };
	Position best;
	int32_t bestScore = INT32_MIN;
	for (size_t i = 0; i < q.size(); ++i) {
		const auto [p, d] = q[i];
		if (d > 0 && !onWay(p) && calStandable(p, player)) {
			const int32_t score = std::min(crowdOpenness(p), CROWD_OPEN_OK) * 10 - d * 3 - std::min(evCheb(p, goal), 10);
			if (score > bestScore) {
				bestScore = score;
				best = p;
			}
		}
		if (d >= CROWD_WAIT_STEPS) {
			continue;
		}
		for (int32_t dx = -1; dx <= 1; ++dx) {
			for (int32_t dy = -1; dy <= 1; ++dy) {
				const Position n(p.x + dx, p.y + dy, p.z);
				const uint64_t key = (static_cast<uint64_t>(n.x) << 16) | n.y;
				if ((dx || dy) && !seen.contains(key) && crowdOpenTile(n)) {
					seen.insert(key);
					q.emplace_back(n, d + 1);
				}
			}
		}
	}
	(void)bot;
	return best.x != 0 ? best : here;
}

void BotEngine::eventCrowdReset(EventRun &run) {
	run.crowdSinceMs = run.crowdProbeMs = run.crowdJobWaitMs = 0;
	run.crowdAt = {};
	run.crowdBlocker = 0;
	run.crowdTimedOut = false;
	run.crowdPushApproachMs = 0; // a new job rolls again; a drag in flight is still read back (crowdPushMs)
	run.crowdPushTries = 0;
	run.crowdPushSeen.clear();
	if (run.crowdPushMs == 0) {
		run.crowdPushTarget = 0;
	}
}

void BotEngine::eventCrowdEnd(BotState &bot, EventRun &run, const char* outcome) {
	if (run.crowdSinceMs == 0) {
		return;
	}
	const int64_t now = OTSYS_TIME();
	const int64_t waited = now - run.crowdSinceMs;
	run.crowdJobWaitMs += waited;
	run.calSinceMs += waited; // the job's own timer does not count the wait
	const bool timeout = std::strcmp(outcome, "timeout") == 0;
	if (std::strcmp(outcome, "push") != 0) { // a wait ended by the bot's own push is counted in the push counters
		(timeout ? s_crowd60sTimeout : s_crowd60sClear)++;
		(timeout ? s_crowdTotTimeout : s_crowdTotClear)++;
		s_crowd60sWaitMsSum += static_cast<uint64_t>(waited);
		s_crowd60sWaitMsMax = std::max<uint32_t>(s_crowd60sWaitMsMax, static_cast<uint32_t>(waited));
	}
	if (crowdLog() || timeout) {
		botlog::debug("[CROWD] wait-end bot='{}' guid={} ev={} outcome={} ms={} jobWaitMs={} at=({},{},{})", bot.name, bot.guid, botevent::eventName(run.ev),
		                outcome, waited, run.crowdJobWaitMs, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	}
	run.crowdSinceMs = 0;
	run.crowdAt = {};
	run.crowdBlocker = 0;
	run.calWalkMs = 0; // walk on at once
	bot.hasWalkTarget = false;
}

// =============================================================================================
// Crowd push: shove the blocker one tile aside, as a player would
// =============================================================================================
// A character the server will not let the bot through (a red-fist tank, a PvP opponent) can still be PUSHED by anyone
// next to him (Push: every player is pushable, never out of a protection zone). So before (and while) it
// waits, a bot rolls botCrowdPushChancePct once per blocker; on a hit it walks up to him along the creature-blind path
// (at most CROWD_PUSH_REACH steps) and drags him through the client's own entry, Game::playerMoveThing: the push runs
// after pushDelay with every stock check (isPushable = not walking and no CannotBePushed flag, ghost, adjacency, throw
// range, BLOCKPATH, somebody on the tile, the PZ / no-PvP exit, Player:onMoveCreature, Tile::queryAdd). The tile is
// botPushTileOk (no stairs, holes, teleports, fields, step-in scripts, houses) off the way and off the spot, the most open
// one farthest from the spot. The result is read back from the map (`[CROWD] push ... ok=1|0`). A miss, a refusal or no
// tile -> the wait. Limits: one push per creature per CROWD_PUSH_TARGET_COOL_MS by anyone (no ping-pong), never back
// at whoever pushed the bot, CROWD_PUSH_TRIES per blocker per job, and a real player at most once per 10 s and 3 times a
// minute across all bots (a bot shoving a player nonstop looks hostile).
// botCrowdPushNpcs (default off): an NPC in the way gets the same roll and push. Off by default because on Global no
// player can push an NPC, and the stock drag refuses every NPC anyway: Npc::isPushable is the NPC file's flags.pushable
// (none sets it), and Game::playerMoveCreature then refuses any NPC whose canInteract(toPos) holds, which is every tile in
// throw range. So the option only acts on a core that lets players push NPCs. A non-pushable NPC is `notpushable` before
// any walk-up, an NPC somebody is talking to is never dragged (`talking`, the wait), and a refusal ends the tries on it.
namespace {
	constexpr int64_t CROWD_PUSH_TARGET_COOL_MS = 5000;
	constexpr int64_t CROWD_PUSH_BACK_MS = 10000;
	constexpr int64_t CROWD_PUSH_REAL_GAP_MS = 10000;
	constexpr size_t CROWD_PUSH_REAL_PER_MIN = 3;
	constexpr uint8_t CROWD_PUSH_TRIES = 3;
	constexpr int32_t CROWD_PUSH_REACH = 4;
	constexpr int64_t CROWD_PUSH_APPROACH_MS = 6000;
	constexpr int64_t CROWD_PUSH_RESOLVE_EXTRA_MS = 1500; // past pushDelay: the walk event (+ a 600 ms re-task when busy)
	constexpr uint16_t CREATURE_CLIENT_ID = 99; // what the client sends as the item id of a dragged creature
	struct CrowdPushedMark {
		int64_t ms = 0;
		uint32_t by = 0;
	};
	std::unordered_map<uint32_t, CrowdPushedMark> s_crowdPushed; // creature id -> last pushed, by whom
	std::unordered_map<uint32_t, std::vector<int64_t>> s_crowdRealPushes; // real player guid -> pushes in the last minute
	const char* crowdKind(const std::shared_ptr<Creature> &c) {
		if (const auto p = c ? c->getPlayer() : nullptr) {
			return p->isBotPlayer() ? "bot" : "player";
		}
		return c && c->getMonster() ? "monster" : "npc";
	}
}

void BotEngine::crowdPushNote(const BotState &bot, const EventRun &run, const char* site, const std::shared_ptr<Creature> &target, bool ok,
                              const char* why, bool force) {
	if (!force && !crowdLog()) {
		return;
	}
	const Position &f = run.crowdPushFrom, &t = run.crowdPushTo;
	botlog::debug("[CROWD] push bot='{}' guid={} ev={} site={} target='{}' kind={} real={} ok={} why={} roll={} tries={} from=({},{},{}) to=({},{},{}) "
	                "at=({},{},{})",
	                bot.name, bot.guid, botevent::eventName(run.ev), site, target ? target->getName() : std::string("?"), crowdKind(target),
	                run.crowdPushReal ? 1 : 0, ok ? 1 : 0, why, std::strcmp(why, "notpushable") == 0 ? "none" : (run.crowdPushHit ? "hit" : "miss"),
	                run.crowdPushTries, f.x, f.y, f.z, t.x, t.y, t.z,
	                bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
}

BotEngine::CrowdPush BotEngine::eventCrowdPush(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, const Position &goal, int32_t dist,
                                               const BotBlockProbe &pr, const char* site) {
	if (pr.kind != BotBlockProbe::Kind::CREATURE || run.crowdPushMs != 0) {
		return CrowdPush::NONE;
	}
	const auto target = g_game().getCreatureByID(pr.blockerId);
	if (!target || target->isRemoved()) {
		return CrowdPush::NONE;
	}
	const auto tp = target->getPlayer();
	const auto npc = tp ? nullptr : target->getNpc();
	if (!tp && (!npc || !g_configManager().getBoolean(BOT_CROWD_PUSH_NPCS))) {
		// a pushable monster is the walk hook's an earlier change push; an NPC only with botCrowdPushNpcs
		return CrowdPush::NONE;
	}
	const int64_t now = OTSYS_TIME();
	// a new blocker: keep the last one's roll and tries for this job, take this one's if he was seen before
	const bool fresh = run.crowdPushTarget != pr.blockerId;
	bool seen = false;
	if (fresh) {
		if (run.crowdPushTarget != 0) {
			auto it = std::ranges::find(run.crowdPushSeen, run.crowdPushTarget, &EventRun::CrowdPushSeen::id);
			if (it == run.crowdPushSeen.end()) {
				run.crowdPushSeen.push_back({ run.crowdPushTarget, run.crowdPushHit, run.crowdPushTries });
			} else {
				it->hit = run.crowdPushHit;
				it->tries = run.crowdPushTries;
			}
		}
		run.crowdPushTarget = pr.blockerId;
		run.crowdPushTargetGuid = tp ? tp->getGUID() : 0;
		run.crowdPushApproachMs = 0;
		run.crowdPushReal = tp && !tp->isBotPlayer(); // an NPC never counts toward the real-player cap
		run.crowdPushNpc = npc != nullptr;
		run.crowdPushTalkNoted = false;
		run.crowdPushFrom = target->getPosition();
		run.crowdPushTo = {};
		run.crowdPushHit = false;
		run.crowdPushTries = 0;
		if (const auto it = std::ranges::find(run.crowdPushSeen, pr.blockerId, &EventRun::CrowdPushSeen::id); it != run.crowdPushSeen.end()) {
			run.crowdPushHit = it->hit;
			run.crowdPushTries = it->tries;
			seen = true;
		}
	}
	if (npc && fresh && !seen) {
		s_crowd60sNpc++;
		s_crowdTotNpc++;
	}
	// the stock drag refuses a CannotBePushed character (a GM, a tutor) or a non-pushable NPC whatever the bot does: no roll,
	// no walk up, the wait
	if (tp ? tp->hasFlag(PlayerFlags_t::CannotBePushed) : !npc->isPushable()) {
		if (fresh && !seen) {
			run.crowdPushTries = CROWD_PUSH_TRIES;
			s_crowd60sPushNotPushable++;
			if (npc) {
				s_crowd60sNpcNotPushable++;
			}
			crowdPushNote(bot, run, site, target, false, "notpushable", false);
		}
		return CrowdPush::NONE;
	}
	// once per blocker per job: a hit pushes, a miss waits (botCrowdPushChancePct, 0 = pure)
	if (fresh && !seen) {
		const int32_t pct = std::clamp(static_cast<int32_t>(g_configManager().getNumber(BOT_CROWD_PUSH_CHANCE_PCT)), 0, 100);
		run.crowdPushHit = pct > 0 && uniform_random(1, 100) <= pct;
		(run.crowdPushHit ? s_crowd60sRollHit : s_crowd60sRollMiss)++;
		(run.crowdPushHit ? s_crowdTotRollHit : s_crowdTotRollMiss)++;
		if (!run.crowdPushHit) {
			crowdPushNote(bot, run, site, target, false, "roll", false);
		}
	}
	if (!run.crowdPushHit || run.crowdPushTries >= CROWD_PUSH_TRIES || !player->listWalkDir.empty()) {
		return CrowdPush::NONE;
	}
	const Position here = player->getPosition();
	const Position b = target->getPosition();
	run.crowdPushFrom = b;
	run.crowdPushTo = {};
	if (b.z != here.z || target->isInGhostMode()) {
		return CrowdPush::NONE;
	}
	if (evCheb(b, here) > 1) {
		// walk up to him along the blind path (the tiles before him hold nobody the bot may not pass)
		if (pr.blockIdx < 1 || pr.blockIdx > CROWD_PUSH_REACH || pr.blockerPos != b) {
			return CrowdPush::NONE;
		}
		if (run.crowdPushApproachMs == 0) {
			run.crowdPushApproachMs = now + CROWD_PUSH_APPROACH_MS;
			run.crowdWalkMs = now;
			goTo(bot, pr.path[static_cast<size_t>(pr.blockIdx - 1)], 0);
		}
		return CrowdPush::HOLD;
	}
	run.crowdPushApproachMs = 0;
	// the stock refusals a bot can see coming (it has no client to read the cancel message from)
	if (!target->isPushable() || !player->canDoAction()) {
		return CrowdPush::NONE; // he is mid-step, or the bot is exhausted: the next probe
	}
	const auto tile = target->getTile();
	if (!tile || tile->getTopVisibleCreature(player) != target) {
		return CrowdPush::NONE; // the drag takes the top creature of the tile: not him
	}
	if (const auto it = tile->getTopDownItem(); it && it->isMovable()) {
		run.crowdPushTries = CROWD_PUSH_TRIES; // the drag would take the item, not him
		crowdPushNote(bot, run, site, target, false, "item", false);
		return CrowdPush::NONE;
	}
	if (const auto it = s_crowdPushed.find(target->getID()); it != s_crowdPushed.end() && now - it->second.ms < CROWD_PUSH_TARGET_COOL_MS) {
		s_crowd60sPushCool++;
		return CrowdPush::NONE; // just pushed by somebody: let him settle
	}
	if (const auto it = s_crowdPushed.find(player->getID()); it != s_crowdPushed.end() && it->second.by == target->getID()
	    && now - it->second.ms < CROWD_PUSH_BACK_MS) {
		run.crowdPushTries = CROWD_PUSH_TRIES; // he just pushed this bot: no shoving match
		s_crowd60sPushCool++;
		crowdPushNote(bot, run, site, target, false, "pushback", false);
		return CrowdPush::NONE;
	}
	if (npc) {
		// never drag an NPC somebody (the bot included) is talking to: the stock code ends a talk when the NPC moves
		// out of reach of its old tile, or the player out of the NPC's reach (canInteract, 4 tiles). The wait re-probes.
		std::shared_ptr<Player> talker;
		for (const auto &c : Spectators().find<Player>(b, false, 5, 5, 5, 5)) {
			if (const auto pl = c ? c->getPlayer() : nullptr; pl && npc->isInteractingWithPlayer(pl->getID())) {
				talker = pl;
				break;
			}
		}
		if (talker) {
			s_crowd60sNpcTalk++;
			if (!run.crowdPushTalkNoted) {
				run.crowdPushTalkNoted = true;
				crowdPushNote(bot, run, site, target, false, "talking", false);
				if (crowdLog()) {
					botlog::debug("[CROWD] npc-talk bot='{}' guid={} npc='{}' talker='{}' talkerKind={} talkerAt=({},{},{})", bot.name, bot.guid, npc->getName(),
					                talker->getName(), talker->isBotPlayer() ? "bot" : "player", talker->getPosition().x, talker->getPosition().y,
					                talker->getPosition().z);
				}
			}
			return CrowdPush::NONE;
		}
	}
	if (run.crowdPushReal) {
		auto &dq = s_crowdRealPushes[tp->getGUID()];
		std::erase_if(dq, [now](int64_t t) { return now - t >= 60000; });
		if ((!dq.empty() && now - dq.back() < CROWD_PUSH_REAL_GAP_MS) || dq.size() >= CROWD_PUSH_REAL_PER_MIN) {
			s_crowd60sPushCap++;
			crowdPushNote(bot, run, site, target, false, "cap", false);
			return CrowdPush::NONE;
		}
	}
	// where to: a free tile next to him, off the way and off the spot, the farthest from the spot, the most open
	auto onWay = [&](const Position &p) {
		return std::find(pr.path.begin(), pr.path.end(), p) != pr.path.end();
	};
	Position to;
	int32_t bestScore = INT32_MIN;
	for (int32_t dx = -1; dx <= 1; ++dx) {
		for (int32_t dy = -1; dy <= 1; ++dy) {
			if (!dx && !dy) {
				continue;
			}
			const Position q(static_cast<uint16_t>(b.x + dx), static_cast<uint16_t>(b.y + dy), b.z);
			if (q == here || (goal.z == q.z && evCheb(q, goal) <= dist) || onWay(q) || !botPushTileOk(target, q)) {
				continue;
			}
			const int32_t score = std::min(evCheb(q, goal), 8) * 3 + std::min(crowdOpenness(q), CROWD_OPEN_OK) * 2 + (evCheb(q, here) > 1 ? 1 : 0);
			if (score > bestScore) {
				bestScore = score;
				to = q;
			}
		}
	}
	if (to.x == 0) {
		run.crowdPushTries = CROWD_PUSH_TRIES;
		s_crowd60sPushNoTile++;
		crowdPushNote(bot, run, site, target, false, "notile", run.crowdPushReal);
		return CrowdPush::NONE;
	}
	run.crowdPushTo = to;
	run.crowdPushMs = now;
	run.crowdPushTries++;
	g_game().playerMoveThing(player->getID(), b, CREATURE_CLIENT_ID, 0, to, 1);
	if (s_crowdPushed.size() > 512) {
		std::erase_if(s_crowdPushed, [now](const auto &kv) { return now - kv.second.ms > 60000; });
	}
	s_crowdPushed[target->getID()] = { now, player->getID() };
	if (run.crowdPushReal) {
		s_crowdRealPushes[tp->getGUID()].push_back(now);
		s_crowd60sPushReal++;
		s_crowdTotPushReal++;
	}
	if (npc) {
		s_crowd60sNpcPush++;
		s_crowdTotNpcPush++;
	}
	s_crowd60sPush++;
	s_crowdTotPush++;
	return CrowdPush::HOLD;
}

BotEngine::CrowdPush BotEngine::eventCrowdPushResolve(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, const Position &goal,
                                                      int32_t dist, const char* site) {
	const int64_t now = OTSYS_TIME();
	const auto target = g_game().getCreatureByID(run.crowdPushTarget);
	if (run.crowdPushMs != 0) {
		// a drag in flight: did he land where the bot put him?
		const Position at = target ? target->getPosition() : Position();
		if (target && at == run.crowdPushTo) {
			run.crowdPushMs = 0;
			s_crowd60sPushOk++;
			s_crowdTotPushOk++;
			if (run.crowdPushNpc) {
				s_crowd60sNpcPushOk++;
				s_crowdTotNpcPushOk++;
			}
			crowdPushNote(bot, run, site, target, true, "moved", run.crowdPushReal || run.crowdPushNpc);
			bot.hasWalkTarget = false;
			run.calWalkMs = 0; // walk on at once
			return CrowdPush::GO;
		}
		if (target && at == run.crowdPushFrom && now - run.crowdPushMs < g_configManager().getNumber(PUSH_DELAY) + CROWD_PUSH_RESOLVE_EXTRA_MS) {
			return CrowdPush::HOLD; // pushDelay, then the walk event
		}
		run.crowdPushMs = 0;
		s_crowd60sPushFail++;
		s_crowdTotPushFail++;
		if (run.crowdPushNpc && target && at == run.crowdPushFrom) {
			run.crowdPushTries = CROWD_PUSH_TRIES; // an NPC refused once is refused again (static rules): no more drags this job
		}
		crowdPushNote(bot, run, site, target, false, !target ? "gone" : (at == run.crowdPushFrom ? "refused" : "moved-away"),
		              run.crowdPushReal || run.crowdPushNpc);
		return CrowdPush::NONE; // refused (or he walked off himself): the wait re-probes
	}
	if (run.crowdPushApproachMs != 0) {
		const Position here = player->getPosition();
		if (!target || target->getPosition().z != here.z) {
			run.crowdPushApproachMs = 0;
			return CrowdPush::NONE;
		}
		if (evCheb(target->getPosition(), here) <= 1) {
			const BotBlockProbe pr = probeBotBlocker(bot, goal, dist);
			if (pr.kind == BotBlockProbe::Kind::NONE) {
				return CrowdPush::HOLD; // probe deferred this tick
			}
			run.crowdPushApproachMs = 0;
			if (pr.kind != BotBlockProbe::Kind::CREATURE || pr.blockerId != run.crowdPushTarget) {
				return CrowdPush::NONE; // the way is open now, or somebody else is in it: the normal walk / wait decides
			}
			return eventCrowdPush(bot, run, player, goal, dist, pr, site);
		}
		if (now >= run.crowdPushApproachMs) {
			run.crowdPushApproachMs = 0;
			run.crowdPushTries = CROWD_PUSH_TRIES;
			crowdPushNote(bot, run, site, target, false, "approach", false);
			return CrowdPush::NONE;
		}
		return CrowdPush::HOLD;
	}
	return CrowdPush::NONE;
}

BotEngine::CrowdStep BotEngine::eventCrowdStep(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, const Position &goal, int32_t dist,
                                               const char* site, bool repick) {
	const int64_t now = OTSYS_TIME();
	const Position here = player->getPosition();
	if (here != run.crowdLastPos) {
		run.crowdLastPos = here;
		run.crowdMovedMs = now;
	}
	if (run.crowdTimedOut) {
		return CrowdStep::TIMEOUT;
	}
	// a push (or the walk up to the blocker) in flight decides first
	if (run.crowdPushMs != 0 || run.crowdPushApproachMs != 0) {
		const auto ps = eventCrowdPushResolve(bot, run, player, goal, dist, site);
		if (ps == CrowdPush::HOLD) {
			return CrowdStep::HOLD;
		}
		if (ps == CrowdPush::GO) {
			eventCrowdEnd(bot, run, "push");
			run.crowdProbeMs = 0;
			run.crowdMovedMs = now; // a fresh stall window before the next look
			return CrowdStep::GO;
		}
		if (run.crowdSinceMs == 0) {
			// no push (refused, the walk up failed, nothing to push): look again NOW, so the bot waits as (the
			// wait pauses the job timer) instead of walking on into the same blocker until the job times out
			run.crowdMovedMs = now - CROWD_STALL_MS;
			run.crowdProbeMs = 0;
		}
	}
	const bool arrived = goal.z == here.z && evCheb(goal, here) <= dist;
	const bool nearGoal = goal.x != 0 && goal.z == here.z && evCheb(goal, here) <= 14;
	if (run.crowdSinceMs == 0) {
		if (arrived || !nearGoal || now - run.crowdMovedMs < CROWD_STALL_MS || now < run.crowdProbeMs) {
			return CrowdStep::GO;
		}
		run.crowdProbeMs = now + CROWD_PROBE_MS;
		const BotBlockProbe pr = probeBotBlocker(bot, goal, dist);
		if (pr.kind != BotBlockProbe::Kind::CREATURE) {
			return CrowdStep::GO;
		}
		if (repick) {
			s_crowd60sRepick++;
			s_crowdTotRepick++;
			if (crowdLog()) {
				botlog::debug("[CROWD] repick bot='{}' guid={} ev={} site={} blocker={} bpos=({},{},{}) goal=({},{},{})", bot.name, bot.guid,
				                botevent::eventName(run.ev), site, pr.blockerIsBot ? "bot" : (pr.blockerIsHuman ? "player" : (pr.blockerIsMonster ? "monster" : "npc")),
				                pr.blockerPos.x, pr.blockerPos.y, pr.blockerPos.z, goal.x, goal.y, goal.z);
			}
			return CrowdStep::REPICK;
		}
		if (pr.blockerIsBot) {
			const auto res = resolveBotBlock(bot, pr, site);
			if (res != BotYieldResult::NONE) {
				s_crowd60sYield++;
				return res == BotYieldResult::QUEUED ? CrowdStep::GO : CrowdStep::HOLD;
			}
		}
		// push him aside (once-per-blocker roll); no push -> the wait below
		if (eventCrowdPush(bot, run, player, goal, dist, pr, site) == CrowdPush::HOLD) {
			return CrowdStep::HOLD;
		}
		run.crowdSinceMs = now;
		run.crowdBlocker = pr.blockerId;
		run.crowdAt = crowdWaitTile(bot, player, goal, pr);
		run.crowdWalkMs = 0;
		s_crowd60sWaits++;
		s_crowdTotWaits++;
		if (crowdLog()) {
			const auto c = g_game().getCreatureByID(pr.blockerId);
			botlog::debug("[CROWD] wait bot='{}' guid={} ev={} site={} blocker='{}' kind={} bpos=({},{},{}) at=({},{},{}) waitAt=({},{},{}) open={} goal=({},{},{}) "
			                "jobWaitMs={}",
			                bot.name, bot.guid, botevent::eventName(run.ev), site, c ? c->getName() : "?",
			                pr.blockerIsBot ? "bot" : (pr.blockerIsHuman ? "player" : (pr.blockerIsMonster ? "monster" : "npc")), pr.blockerPos.x, pr.blockerPos.y,
			                pr.blockerPos.z, here.x, here.y, here.z, run.crowdAt.x, run.crowdAt.y, run.crowdAt.z, crowdOpenness(run.crowdAt), goal.x, goal.y,
			                goal.z, run.crowdJobWaitMs);
		}
	} else if (now >= run.crowdProbeMs) {
		run.crowdProbeMs = now + CROWD_PROBE_MS;
		const BotBlockProbe pr = probeBotBlocker(bot, goal, dist);
		if (pr.kind == BotBlockProbe::Kind::CREATURE || pr.kind == BotBlockProbe::Kind::NONE) {
			if (run.crowdJobWaitMs + (now - run.crowdSinceMs) >= CROWD_WAIT_MS) {
				eventCrowdEnd(bot, run, "timeout");
				run.crowdTimedOut = true;
				return CrowdStep::TIMEOUT;
			}
			if (pr.kind == BotBlockProbe::Kind::CREATURE && pr.blockerIsBot && resolveBotBlock(bot, pr, site) != BotYieldResult::NONE) {
				s_crowd60sYield++;
				eventCrowdEnd(bot, run, "yield");
				return CrowdStep::GO;
			}
			// a new blocker rolls; a hit with tries left pushes (the bot stands still while the drag runs)
			if (pr.kind == BotBlockProbe::Kind::CREATURE && eventCrowdPush(bot, run, player, goal, dist, pr, site) == CrowdPush::HOLD) {
				return CrowdStep::HOLD;
			}
		} else {
			eventCrowdEnd(bot, run, "clear");
			return CrowdStep::GO;
		}
	}
	// waiting: on the wait tile, facing the way
	if (run.crowdAt.x != 0 && here != run.crowdAt && now - run.crowdWalkMs > 2000) {
		run.crowdWalkMs = now;
		goTo(bot, run.crowdAt, 0);
	}
	return CrowdStep::HOLD;
}

// A job's timer ran out. `unreachable` only when there is no way at all; somebody standing in it is `blocked`.
bool BotEngine::eventCalGiveUp(BotState &bot, EventRun &run, const Position &goal, int32_t dist, const char* why) {
	const Position here = bot.currentPos;
	bool blocked = run.crowdTimedOut;
	if (!blocked && goal.x != 0 && goal.z == here.z && evCheb(goal, here) <= 14) {
		blocked = probeBotBlocker(bot, goal, dist).kind == BotBlockProbe::Kind::CREATURE;
	}
	(blocked ? s_crowd60sGiveBlocked : s_crowd60sGiveUnreach)++;
	(blocked ? s_crowdTotGiveBlocked : s_crowdTotGiveUnreach)++;
	eventCalSkip(bot, run, blocked ? "blocked" : why);
	return blocked;
}

bool BotEngine::eventCalPerform(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player) {
	const int64_t now = OTSYS_TIME();
	if (now < run.nextActMs) {
		return true;
	}
	run.nextActMs = now + 400;
	const Position here = player->getPosition();
	bot.currentPos = here;
	// Vintage: Emilie's teleport takes the bot to the cellar, Gruffy's back to Thais (the run's site follows).
	if (run.ev == EventId::VINTAGE_CELLAR) {
		const uint8_t s = calInBox(kCellarBox, here) ? 1 : 0;
		if (s != run.site) {
			run.site = s;
			run.calIdx = -1;
			run.calTalk.clear();
			run.calTalkIdx = 0;
			calCnt(run.ev, s == 1 ? "cellarIn" : "cellarOut")++;
			botlog::debug("[EVENT] cal vintage {} bot='{}' guid={} at=({},{},{})", s == 1 ? "cellar-in" : "cellar-out", bot.name, bot.guid, here.x, here.y, here.z);
		}
	}
	const auto* site = eventCalSite(run);
	if (site) {
		const auto &r = site->region;
		const bool nearSite = here.x + DISPLACED_MARGIN >= r.x0 && here.x <= r.x1 + DISPLACED_MARGIN && here.y + DISPLACED_MARGIN >= r.y0 && here.y <= r.y1 + DISPLACED_MARGIN
			&& here.z >= r.z0 && here.z <= r.z1;
		if (!nearSite) {
			endEventRun(bot, "displaced", true);
			return false;
		}
	}
	const int32_t maxHp = std::max<int32_t>(1, player->getMaxHealth());
	botevent::Ctx c;
	c.active = eventPerformActive(bot, run);
	c.engaged = run.targetId != 0;
	c.performLeftMs = run.performUntilMs - now;
	c.hpPct = static_cast<int32_t>(static_cast<int64_t>(player->getHealth()) * 100 / maxHp);
	c.retreatHpPct = static_cast<int32_t>(g_configManager().getNumber(BOT_EVENT_RETREAT_HP_PCT));
	c.calTalking = !run.calTalk.empty();
	switch (run.ev) {
		case EventId::SPRING_NESTS:
			return eventCalSpring(bot, run, player, c);
		case EventId::ANNI_PINATA:
			return eventCalPinata(bot, run, player, c);
		case EventId::BEW_CAULDRON:
			return eventCalBewitched(bot, run, player, c);
		case EventId::ANNI_RAGS:
			return eventCalRags(bot, run, player, c);
		case EventId::VINTAGE_CELLAR:
			return eventCalVintage(bot, run, player, c);
		case EventId::COLOURS_TAG:
			return eventCalColours(bot, run, player, c);
		case EventId::LULLABY_INFANT:
			return eventCalLullaby(bot, run, player, c);
		default:
			endEventRun(bot, "no_strategy", true);
			return false;
	}
}

// The decision for this tick (logged on change).
botevent::Act BotEngine::eventCalDecide(BotState &bot, EventRun &run, const botevent::Ctx &c, const char* detail) {
	const auto d = botevent::decide(botevent::strategyFor(run.ev, 1), c);
	if (run.lastAct != botevent::actName(d.act)) {
		run.lastAct = botevent::actName(d.act);
		castLog(bot, fmt::format("EVENT: {} ({})", run.lastAct, d.why));
		botlog::debug("[EVENT] act bot='{}' guid={} ev={} act={} why={} {} at=({},{},{})", bot.name, bot.guid, botevent::eventName(run.ev), run.lastAct, d.why,
		                detail ? detail : "", bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	}
	if (d.act == Act::LEAVE || d.act == Act::RETREAT) {
		eventCalLeave(bot, run, d.why);
	}
	return d.act;
}

// A job given up (a nest, a tile, a target): counted, skipped for the rest of the run.
void BotEngine::eventCalSkip(BotState &bot, EventRun &run, const char* why) {
	run.calFails++;
	calCnt(run.ev, why)++;
	botlog::debug("[EVENT] cal skip bot='{}' guid={} ev={} job={} why={} sec={} at=({},{},{}) goal=({},{},{})", bot.name, bot.guid, botevent::eventName(run.ev),
	                run.calIdx, why, (OTSYS_TIME() - run.calSinceMs) / 1000, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, run.calPos.x, run.calPos.y,
	                run.calPos.z);
	if (run.calIdx >= 0) {
		run.calSkip.push_back(run.calIdx);
	}
	run.calIdx = -1;
	run.calTries = 0;
	eventCrowdReset(run); //
	bot.hasWalkTarget = false;
	clearPlannerWalk(bot.guid);
	run.leg = Leg::STUCK;
}

// ---- Spring into Life: walk to the town's hidden nests, use each once (the official Spring into Life quest details) ----
bool BotEngine::eventCalSpring(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, botevent::Ctx &c) {
	const int64_t now = OTSYS_TIME();
	const Position here = player->getPosition();
	const auto &rec = calPlayerRec(player, bot.guid, "spring_into_life", "nests", run.calDirty ? 0 : 5000);
	run.calDirty = false;
	const std::string found = rec.found && static_cast<int32_t>(rec.n("occ")) == calOcc(0) ? rec.s("found") : std::string();
	// the use landed: the core's record has the nest
	if (run.calIdx >= 0 && botevent::cal::nestFound(found, run.calIdx)) {
		run.calJobs++;
		calCnt(run.ev, "nests")++;
		botlog::debug("[EVENT] cal nest bot='{}' guid={} nest={} where='{}' tries={} sec={} runNests={}", bot.name, bot.guid, run.calIdx,
		                kSpGroup[run.calIdx / 5].name, run.calTries, (now - run.calSinceMs) / 1000, run.calJobs);
		castLog(bot, "EVENT: found a surprise nest");
		run.calSkip.push_back(run.calIdx);
		run.calIdx = -1;
		run.calTries = 0;
	}
	const int32_t g = std::min<int32_t>(run.site, SP_GROUPS - 1);
	botevent::Pt pts[5];
	bool open[5];
	for (int32_t k = 0; k < 5; ++k) {
		const int32_t i = g * 5 + k;
		pts[k] = kNest[i];
		open[k] = s_cal.spOnMap[i] && !botevent::cal::nestFound(found, i) && s_cal.spBad[i] < CAL_BAD_AFTER
			&& std::find(run.calSkip.begin(), run.calSkip.end(), i) == run.calSkip.end();
	}
	if (run.calIdx < 0) {
		const int32_t k = botevent::cal::pickNearest(pts, open, 5, toPt(here));
		if (k >= 0) {
			run.calIdx = g * 5 + k;
			run.calPos = toPos(kNest[run.calIdx]);
			run.calSinceMs = now;
			run.calTries = 0;
			eventCrowdReset(run); //
		}
	}
	c.calDone = run.calIdx < 0;
	c.calWork = run.calIdx >= 0 && run.calPos.z == here.z && evCheb(run.calPos, here) <= 1;
	const auto act = eventCalDecide(bot, run, c, fmt::format("nest={} open={}", run.calIdx, std::count(open, open + 5, true)).c_str());
	switch (act) {
		case Act::PLAY: {
			const auto nest = calItemOn(run.calPos, kNestId);
			if (!nest || run.calTries >= 3) {
				eventCalSkip(bot, run, nest ? "useFails" : "nestGone");
				return true;
			}
			calUseMap(player, run.calPos, nest);
			run.calTries++;
			run.calDirty = true;
			run.nextActMs = now + uniform_random(900, 1600);
			return true;
		}
		case Act::SEARCH: {
			if (run.calIdx < 0) {
				return true;
			}
			const auto crowd = eventCrowdStep(bot, run, player, run.calPos, 1, "nest", false); //
			if (crowd == CrowdStep::HOLD) {
				return true;
			}
			if (crowd == CrowdStep::TIMEOUT || now - run.calSinceMs > CAL_JOB_MS) {
				const int32_t idx = run.calIdx;
				if (!eventCalGiveUp(bot, run, run.calPos, 1, "unreachable")) {
					s_cal.spBad[idx]++; // blocked by somebody is no bad nest
				}
				return true;
			}
			eventCalWalk(bot, run, player, run.calPos, 1);
			return true;
		}
		default:
			return true;
	}
}

// ---- Tibia Anniversary, party time: the Pinata Dragons round Thais (Piñata Dragon) ---------------------
bool BotEngine::eventCalPinata(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, botevent::Ctx &c) {
	const int64_t now = OTSYS_TIME();
	const Position here = player->getPosition();
	std::shared_ptr<Creature> target = run.targetId ? g_game().getCreatureByID(run.targetId) : nullptr;
	if (run.targetId != 0 && (!target || target->isRemoved() || target->getHealth() <= 0)) {
		run.calJobs++;
		run.kills++;
		calCnt(run.ev, "kills")++;
		botlog::debug("[EVENT] cal pinata-kill bot='{}' guid={} spot={} sec={} runKills={}", bot.name, bot.guid, run.calIdx, (now - run.calSinceMs) / 1000, run.calJobs);
		eventStopAttack(bot, player);
		run.targetId = 0;
		run.calIdx = -1;
		target = nullptr;
	}
	if (!target) {
		// a piñata in view on the bot's floor first, else the nearest spot with one (crowd-aware)
		int32_t dist[AN_SPOTS], crowd[AN_SPOTS];
		for (int32_t i = 0; i < AN_SPOTS; ++i) {
			const bool skip = std::find(run.calSkip.begin(), run.calSkip.end(), i) != run.calSkip.end();
			dist[i] = s_cal.anPinata[i] != 0 && !skip ? botevent::cal::tripCost(kPinataSpot[i], toPt(here)) : -1;
			crowd[i] = 0;
		}
		for (const auto &[gd, r] : eventRuns_) {
			if (gd != bot.guid && r.ev == EventId::ANNI_PINATA && r.calIdx >= 0 && r.calIdx < AN_SPOTS) {
				crowd[r.calIdx]++;
			}
		}
		const int32_t pick = botevent::cal::pickTarget(dist, crowd, AN_SPOTS, AN_PINATA_CROWD);
		if (pick != run.calIdx) {
			run.calIdx = pick;
			run.calSinceMs = now;
			eventCrowdReset(run); //
			run.calPos = pick >= 0 ? toPos(kPinataSpot[pick]) : Position();
		}
		if (pick >= 0 && run.calPos.z == here.z && evCheb(run.calPos, here) <= 6) {
			target = g_game().getCreatureByID(s_cal.anPinata[pick]);
		}
	}
	c.calFight = target != nullptr;
	c.calDone = run.calIdx < 0 && s_cal.anPinatas == 0;
	const auto act = eventCalDecide(bot, run, c, fmt::format("spot={} up={}", run.calIdx, s_cal.anPinatas).c_str());
	switch (act) {
		case Act::ATTACK:
			if (target) {
				eventAttack(bot, run, player, target);
			}
			return true;
		case Act::SEARCH:
			if (run.calIdx < 0) {
				return true;
			}
			if (const auto crowd = eventCrowdStep(bot, run, player, run.calPos, 4, "pinata", false); crowd == CrowdStep::HOLD) { //
				return true;
			} else if (crowd == CrowdStep::TIMEOUT || now - run.calSinceMs > CAL_JOB_MS) {
				eventCalGiveUp(bot, run, run.calPos, 4, "unreachable");
				return true;
			}
			eventCalWalk(bot, run, player, run.calPos, 4);
			return true;
		default:
			return true;
	}
}

// ---- Tibia Anniversary: old rags on the sewing table (Sewing Table, "Old Rag") -------------------------
bool BotEngine::eventCalRags(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, botevent::Ctx &c) {
	const int64_t now = OTSYS_TIME();
	const Position here = player->getPosition();
	if (!run.calHauled) {
		run.calHauled = true;
		if (calCarried(player, kRagId) == 0 && calHaulDue(bot.guid, run.ev, now)) {
			// cyclopes, wolves, trolls and bears drop a rag at 0.55 % (anniversary.lua RAG_CHANCE): 1-3 over a few hunts
			const int32_t n = calGive(player, kRagId, botevent::cal::haul(1, 3, uniform_random(0, 99)));
			calHaulMark(bot.guid, run.ev, now);
			calCnt(run.ev, "hauled") += n;
			botlog::debug("[EVENT] cal haul bot='{}' guid={} ev=anni_rags item={} n={}", bot.name, bot.guid, kRagId, n);
		}
	}
	const int32_t rags = calCarried(player, kRagId);
	const int64_t nowTs = static_cast<int64_t>(std::time(nullptr));
	const auto table = calItemOn(kSewingPos, kSewingTable);
	c.calDone = rags == 0 || s_cal.anPartyUntil > nowTs || !table;
	c.calWork = !c.calDone && kSewingPos.z == here.z && evCheb(kSewingPos, here) <= 1;
	const auto act = eventCalDecide(bot, run, c, fmt::format("rags={} world={}/30", rags, s_cal.anRags).c_str());
	if (act == Act::PLAY) {
		const auto rag = g_game().findItemOfType(player, kRagId, true, -1);
		const int32_t before = rags;
		calUseWith(player, rag, kSewingPos, table, nullptr);
		if (calCarried(player, kRagId) < before) {
			run.calJobs++;
			calCnt(run.ev, "rags")++;
			botlog::debug("[EVENT] cal rag bot='{}' guid={} left={} world={}/30", bot.name, bot.guid, before - 1, s_cal.anRags + 1);
		} else if (++run.calTries >= 3) {
			eventCalSkip(bot, run, "useFails");
			eventCalLeave(bot, run, "use_failed");
		}
		run.nextActMs = now + uniform_random(1100, 2000);
	} else if (act == Act::SEARCH) {
		// a free tile next to the table (the crowd queues round it)
		if (run.calPos.x == 0 || (run.calPos != here && !calStandable(run.calPos, player))) {
			run.calPos = {};
			for (int32_t dy = -1; dy <= 1 && run.calPos.x == 0; ++dy) {
				for (int32_t dx = -1; dx <= 1 && run.calPos.x == 0; ++dx) {
					const Position p(kSewingPos.x + dx, kSewingPos.y + dy, kSewingPos.z);
					if ((dx || dy) && calStandable(p, player)) {
						run.calPos = p;
					}
				}
			}
		}
		if (run.calPos.x != 0) {
			eventCalWalk(bot, run, player, run.calPos, 0);
		} else if (now - run.calSinceMs > CAL_JOB_MS) {
			eventCalLeave(bot, run, "table_crowded");
		}
	}
	return true;
}

// ---- Bewitched: the phase's ingredient into the cauldron, the Bane Bringer raid below (the official Bewitched quest details)
bool BotEngine::eventCalBewitched(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, botevent::Ctx &c) {
	const int64_t now = OTSYS_TIME();
	const Position here = player->getPosition();
	const int32_t missing = botevent::cal::bewMissing(s_cal.bwGot, 200, s_cal.bwResult);
	const bool fighter = player->getLevel() >= BEW_RAID_LEVEL;
	// the raid: a raider in view on the bot's floor (z13), the nearest
	std::shared_ptr<Creature> target = run.targetId ? g_game().getCreatureByID(run.targetId) : nullptr;
	if (run.targetId != 0 && (!target || target->isRemoved() || target->getHealth() <= 0)) {
		run.kills++;
		calCnt(run.ev, "raidKills")++;
		eventStopAttack(bot, player);
		run.targetId = 0;
		target = nullptr;
	}
	if (!target && fighter && s_cal.bwRaid > 0 && here.z == kBewRaidBox.z0) {
		int32_t best = INT32_MAX;
		for (const auto id : s_cal.bwRaiders) {
			const auto m = g_game().getCreatureByID(id);
			if (m && m->getHealth() > 0 && m->getPosition().z == here.z && evCheb(m->getPosition(), here) <= 7 && evCheb(m->getPosition(), here) < best) {
				best = evCheb(m->getPosition(), here);
				target = m;
			}
		}
	}
	// the delivery: the phase's ingredient from the bot's hunts, once per haul cooldown
	const uint16_t ing = static_cast<uint16_t>(s_cal.bwIng);
	if (!run.calHauled && missing > 0 && ing != 0 && calHaulDue(bot.guid, run.ev, now)) {
		run.calHauled = true;
		const int32_t n = calGive(player, ing, std::min(missing, botevent::cal::haul(5, 25, uniform_random(0, 99))));
		calHaulMark(bot.guid, run.ev, now);
		calCnt(run.ev, "hauled") += n;
		run.calPrev = ing;
		botlog::debug("[EVENT] cal haul bot='{}' guid={} ev=bew_cauldron item={} n={} phase={} got={}/200", bot.name, bot.guid, ing, n, s_cal.bwPhase, s_cal.bwGot);
	}
	const int32_t carried = ing ? calCarried(player, ing) : 0;
	const bool deliver = carried > 0 && missing > 0 && s_cal.bwEdge.x != 0;
	const bool raidJob = fighter && s_cal.bwRaid > 0;
	c.calFight = target != nullptr;
	c.calDone = !deliver && !raidJob;
	c.calWork = deliver && here.z == s_cal.bwEdge.z && evCheb(s_cal.bwEdge, here) <= 1;
	const auto act = eventCalDecide(bot, run, c, fmt::format("ing={} carried={} missing={} raid={}", ing, carried, missing, s_cal.bwRaid).c_str());
	switch (act) {
		case Act::ATTACK:
			if (target) {
				eventAttack(bot, run, player, target);
			}
			return true;
		case Act::PLAY: {
			const auto edge = calItemOn(s_cal.bwEdge, kCauldronEdge);
			const auto item = g_game().findItemOfType(player, ing, true, -1);
			const int32_t gotBefore = s_cal.bwGot;
			calUseMapOn(player, s_cal.bwEdge, edge, item);
			const int32_t after = calCarried(player, ing);
			if (after < carried) {
				run.calJobs += carried - after;
				calCnt(run.ev, "delivered") += carried - after;
				calCnt(run.ev, "deliveries")++;
				botlog::debug("[EVENT] cal cauldron bot='{}' guid={} item={} n={} phase={} got={}->{}", bot.name, bot.guid, ing, carried - after, s_cal.bwPhase, gotBefore,
				                gotBefore + carried - after);
				castLog(bot, "EVENT: the ingredients went into the witches' cauldron");
			} else if (++run.calTries >= 3) {
				eventCalSkip(bot, run, "useFails");
				eventCalLeave(bot, run, "use_failed");
			}
			run.nextActMs = now + uniform_random(1200, 2200);
			return true;
		}
		case Act::SEARCH: {
			if (run.calSinceMs == 0) {
				run.calSinceMs = now;
			}
			if (deliver) {
				// the front tile held by somebody the bot may not pass (a red-fist tank, a PvP opponent) -> any free tile
				// next to the edge, as a player uses it from wherever there is room
				bool frontHeld = false;
				if (s_cal.bwEdgeFront.x != 0 && s_cal.bwEdgeFront != here) {
					if (const auto t = g_game().map.getTile(s_cal.bwEdgeFront); t && t->getCreatures()) {
						for (const auto &cr : *t->getCreatures()) {
							frontHeld = frontHeld || (cr && cr != player && !botPassesThrough(player, cr));
						}
					}
				}
				const Position goal = s_cal.bwEdgeFront.x && !frontHeld ? s_cal.bwEdgeFront : s_cal.bwEdge;
				const int32_t reach = s_cal.bwEdgeFront.x && !frontHeld ? 0 : 1;
				// somebody it may not pass in the 1-wide passage -> wait beside it, bounded
				const auto crowd = eventCrowdStep(bot, run, player, goal, reach, "cauldron", false);
				if (crowd == CrowdStep::HOLD) {
					return true;
				}
				if (crowd == CrowdStep::TIMEOUT || now - run.calSinceMs > CAL_JOB_MS * 2) {
					const bool blocked = eventCalGiveUp(bot, run, goal, reach, "unreachable");
					eventCalLeave(bot, run, blocked ? "blocked" : "unreachable");
					return true;
				}
				eventCalWalk(bot, run, player, goal, reach);
				return true;
			}
			// down to the raid room: the nearest raider
			Position goal;
			int32_t best = INT32_MAX;
			for (const auto id : s_cal.bwRaiders) {
				if (const auto m = g_game().getCreatureByID(id); m && m->getHealth() > 0) {
					const int32_t d = botevent::cal::tripCost(toPt(m->getPosition()), toPt(here));
					if (d < best) {
						best = d;
						goal = m->getPosition();
					}
				}
			}
			if (goal.x != 0) {
				eventCalWalk(bot, run, player, goal, 3);
			}
			return true;
		}
		default:
			return true;
	}
}

// ---- Annual Autumn Vintage: Emilie -> the cellar: moulds, treading, sugar, water, pests -> Gruffy ------------------
bool BotEngine::eventCalVintage(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, botevent::Ctx &c) {
	const int64_t now = OTSYS_TIME();
	const int64_t nowTs = static_cast<int64_t>(std::time(nullptr));
	const Position here = player->getPosition();
	const bool inCellar = run.site == 1;
	int32_t bunches = calCarried(player, kBunchId);
	if (!run.calHauled) {
		run.calHauled = true;
		if (bunches < 3 && calHaulDue(bot.guid, run.ev, now)) {
			// 5.25 % per kill of 43 creatures (autumn_vintage.lua DROP_CHANCE): 3-12 from the bot's hunts
			const int32_t n = calGive(player, kBunchId, botevent::cal::haul(3, 12, uniform_random(0, 99)));
			calHaulMark(bot.guid, run.ev, now);
			calCnt(run.ev, "hauled") += n;
			bunches += n;
			botlog::debug("[EVENT] cal haul bot='{}' guid={} ev=vintage_cellar item={} n={}", bot.name, bot.guid, kBunchId, n);
		}
	}
	if (!inCellar) {
		// Emilie: "mission" -> "yes" (3 bunches, not taken) -> "yes": the cellar. Or the run is over: it ends in Thais.
		const auto emilie = calNpc(kEmiliePos, "emilie", 6);
		if (!run.calTalk.empty()) {
			c.calTalking = true;
		}
		const bool wantIn = bunches >= 3 || s_cal.avVat == Vat::TREAD;
		c.calDone = !wantIn || run.calTalkTries >= 3 || run.calLeft;
		c.calNeedTalk = wantIn && emilie != nullptr && emilie->getPosition().z == here.z && evCheb(emilie->getPosition(), here) <= 3;
		const auto act = eventCalDecide(bot, run, c, fmt::format("bunches={} emilie={} vat={}", bunches, emilie ? 1 : 0, botevent::cal::vatName(s_cal.avVat)).c_str());
		if (act == Act::TALK) {
			if (run.calTalk.empty()) {
				if (bunches < 3) {
					eventCalLeave(bot, run, "no_bunches");
					return true;
				}
				run.calTalk = { "hi", "mission", "yes", "yes" };
				run.calTalkIdx = 0;
				run.calTalkTries++;
				calCnt(run.ev, "emilieTalks")++;
			}
			if (!eventCalTalk(bot, run, player, emilie)) {
				run.nextActMs = now + 1500; // the teleport lands on the next tick (cellar-in), else another try
			}
		} else if (act == Act::SEARCH) {
			if (run.calSinceMs == 0) {
				run.calSinceMs = now;
			}
			if (!emilie && now - run.calSinceMs > 30000) {
				eventCalSkip(bot, run, "npcAbsent");
				eventCalLeave(bot, run, "npc_absent");
				return true;
			}
			eventCalWalk(bot, run, player, emilie ? emilie->getPosition() : kEmiliePos, 2);
		}
		return true;
	}

	// In the cellar. Leaving = Gruffy's "transport".
	if (run.calLeft) {
		const auto gruffy = calNpc(kGruffyPos, "gruffy", 6);
		if (!run.calTalk.empty()) {
			eventCalTalk(bot, run, player, gruffy);
			return true;
		}
		if (gruffy && gruffy->getPosition().z == here.z && evCheb(gruffy->getPosition(), here) <= 3) {
			if (run.calTalkTries >= 6) {
				calCnt(run.ev, "gruffyFails")++;
				endEventRun(bot, "exit_stuck", true);
				return false;
			}
			run.calTalk = { "hi", "transport", "yes" };
			run.calTalkIdx = 0;
			run.calTalkTries++;
			calCnt(run.ev, "gruffyTalks")++;
			eventCalTalk(bot, run, player, gruffy);
			return true;
		}
		eventCalWalk(bot, run, player, gruffy ? gruffy->getPosition() : kGruffyPos, 2);
		return true;
	}
	const auto &me = calPlayerRec(player, bot.guid, "autumn_vintage", "me", run.calDirty ? 0 : 10000);
	run.calDirty = false;
	const bool dayOver = me.found && nowTs - static_cast<int64_t>(me.n("dayStart")) < 22 * 3600 && me.n("dayCount") >= 10;
	const Vat vat = s_cal.avVat;
	const VatNeed need = s_cal.avNeed;
	const bool onVat = calInBox(kVatBox, here);
	// the foe: a Berrypest in view
	std::shared_ptr<Creature> target = run.targetId ? g_game().getCreatureByID(run.targetId) : nullptr;
	if (run.targetId != 0 && (!target || target->isRemoved() || target->getHealth() <= 0)) {
		run.kills++;
		calCnt(run.ev, "pestKills")++;
		eventStopAttack(bot, player);
		run.targetId = 0;
		target = nullptr;
	}
	if (!target && need == VatNeed::PESTS) {
		int32_t best = INT32_MAX;
		for (const auto id : s_cal.avPests) {
			if (const auto m = g_game().getCreatureByID(id); m && m->getHealth() > 0 && evCheb(m->getPosition(), here) < best) {
				best = evCheb(m->getPosition(), here);
				target = m;
			}
		}
	}
	// the job
	enum class Job : uint8_t { NONE, MOULD, TREAD, SUGAR_FETCH, SUGAR_THROW, WATER_FILL, WATER_POUR, WAIT };
	Job job = Job::NONE;
	const auto bucket = g_game().findItemOfType(player, kBucketId, true, -1);
	if (vat == Vat::FILL) {
		job = (!dayOver && bunches > 0 && !s_cal.avMoulds.empty()) ? Job::MOULD : Job::WAIT;
	} else if (vat == Vat::TREAD) {
		if (need == VatNeed::NONE) {
			job = Job::TREAD;
		} else if (need == VatNeed::SUGAR) {
			job = calCarried(player, kSugarId) > 0 ? Job::SUGAR_THROW : Job::SUGAR_FETCH;
		} else if (need == VatNeed::WATER) {
			if (!bucket && !run.calTool) {
				run.calTool = true;
				calGive(player, kBucketId, 1, 0); // a bucket from a shop (players bring one: "Buckets and water are down on the left")
				calCnt(run.ev, "buckets")++;
			}
			const auto b = g_game().findItemOfType(player, kBucketId, true, -1);
			job = !b ? Job::WAIT : (b->getSubType() == 0 ? Job::WATER_FILL : Job::WATER_POUR);
		} else {
			job = Job::WAIT; // pests: the fight node takes them
		}
	} else {
		job = Job::WAIT; // the vat is being emptied (pause), or unknown
	}
	// the vat tile is the treading job's only; another job (sugar, water, pests, the moulds) drops it, so the next
	// treading picks a fresh tile with a fresh 30 s timer (a kept tile timed out at once: `tileUnreachable sec=255`).
	if (job != Job::TREAD && run.calIdx >= 0) {
		run.calIdx = -1;
		eventCrowdReset(run);
	}
	// where the job is
	Position goal;
	int32_t reach = 1;
	switch (job) {
		case Job::MOULD: {
			int32_t best = INT32_MAX;
			for (const auto &m : s_cal.avMoulds) {
				if (evCheb(m, here) < best) {
					best = evCheb(m, here);
					goal = m;
				}
			}
			break;
		}
		case Job::TREAD: {
			if (run.calIdx >= 0 && run.calIdx < static_cast<int32_t>(s_cal.avTiles.size()) && s_cal.avStage[run.calIdx] >= 5) {
				run.calIdx = -1; // smooth now (by this bot or another)
			}
			if (run.calIdx < 0 && !s_cal.avTiles.empty()) {
				const size_t n = s_cal.avTiles.size();
				std::vector<botevent::Pt> pts(n);
				std::vector<uint8_t> claimed(n, 0);
				std::vector<uint8_t> stage = s_cal.avStage;
				for (size_t i = 0; i < n; ++i) {
					pts[i] = toPt(s_cal.avTiles[i]);
					if (s_cal.avTiles[i] == here) {
						stage[i] = 5; // the tile it stands on: a treading step is the step onto another tile
					}
				}
				for (const auto &[gd, r] : eventRuns_) {
					if (gd != bot.guid && r.ev == EventId::VINTAGE_CELLAR && r.calIdx >= 0 && r.calIdx < static_cast<int32_t>(n)) {
						claimed[static_cast<size_t>(r.calIdx)] = 1;
					}
				}
				// a tile somebody stands on whom the bot may not pass (Player::wouldWalkthrough) is taken; so are the last
				// few tiles this run gave up (a repick must not take the same one back)
				for (size_t i = 0; i < n; ++i) {
					if (claimed[i]) {
						continue;
					}
					if (const auto t = g_game().map.getTile(s_cal.avTiles[i]); t && t->getCreatures()) {
						for (const auto &cr : *t->getCreatures()) {
							if (cr && cr != player && !botPassesThrough(player, cr)) {
								claimed[i] = 1;
								break;
							}
						}
					}
				}
				for (size_t k = run.calSkip.size() > 8 ? run.calSkip.size() - 8 : 0; k < run.calSkip.size(); ++k) {
					if (run.calSkip[k] >= 0 && run.calSkip[k] < static_cast<int32_t>(n)) {
						claimed[static_cast<size_t>(run.calSkip[k])] = 1;
					}
				}
				std::unique_ptr<bool[]> cl(new bool[n]);
				for (size_t i = 0; i < n; ++i) {
					cl[i] = claimed[i] != 0;
				}
				run.calIdx = botevent::cal::vatPick(pts.data(), stage.data(), cl.get(), static_cast<int32_t>(n), toPt(here), 5);
				run.calSinceMs = now;
				eventCrowdReset(run); //
			}
			if (run.calIdx >= 0) {
				goal = s_cal.avTiles[static_cast<size_t>(run.calIdx)];
				reach = 0;
			}
			break;
		}
		case Job::SUGAR_FETCH:
			if (!s_cal.avHeaps.empty()) {
				goal = s_cal.avHeaps[static_cast<size_t>(bot.guid % s_cal.avHeaps.size())];
			}
			break;
		case Job::WATER_FILL:
			if (!s_cal.avFountains.empty()) {
				goal = s_cal.avFountains[static_cast<size_t>(bot.guid % s_cal.avFountains.size())];
			}
			break;
		case Job::SUGAR_THROW:
		case Job::WATER_POUR:
			// from inside the vat (the vat's border blocks a throw from outside)
			if (!onVat && !s_cal.avTiles.empty()) {
				goal = s_cal.avTiles[static_cast<size_t>(bot.guid % s_cal.avTiles.size())];
				reach = 0;
			} else {
				goal = here;
				reach = 0;
			}
			break;
		default:
			break;
	}
	c.calFight = target != nullptr;
	// nothing left for this bot while the vat fills: its berries are in (or today's ten are), the treading is the others'
	c.calDone = (dayOver || bunches == 0) && vat == Vat::FILL;
	c.calWork = job != Job::NONE && job != Job::WAIT && goal.x != 0 && goal.z == here.z && evCheb(goal, here) <= reach;
	const auto act = eventCalDecide(bot, run, c,
	                                fmt::format("vat={} need={} job={} bunches={} goal=({},{},{})", botevent::cal::vatName(vat), botevent::cal::needName(need),
	                                            static_cast<int>(job), bunches, goal.x, goal.y, goal.z)
	                                    .c_str());
	if (act == Act::LEAVE || act == Act::RETREAT) {
		// eventCalLeave set LEAVE; the cellar's way out is Gruffy (eventCalLeaveStep keeps the run in perform for it)
		run.phase = Phase::PERFORM;
		run.calLeft = true;
		run.calTalkTries = 0;
		return true;
	}
	switch (act) {
		case Act::ATTACK:
			if (target) {
				eventAttack(bot, run, player, target);
			}
			return true;
		case Act::PLAY: {
			switch (job) {
				case Job::MOULD: {
					const auto bunch = g_game().findItemOfType(player, kBunchId, true, -1);
					calUseWith(player, bunch, goal, calItemOn(goal, kMouldId), nullptr);
					if (calCarried(player, kBunchId) < bunches) {
						run.calJobs++;
						calCnt(run.ev, "bunches")++;
					} else {
						calCnt(run.ev, "mouldRefused")++;
						run.calDirty = true;
					}
					run.nextActMs = now + uniform_random(900, 1500);
					break;
				}
				case Job::TREAD: {
					// on the tile: the core's step-in raised it; next tile
					calCnt(run.ev, "steps")++;
					run.calJobs++;
					run.calIdx = -1;
					run.nextActMs = now + 150;
					break;
				}
				case Job::SUGAR_FETCH: {
					const auto heap = calItemOnRange(goal, 12262, 12274);
					calUseMap(player, goal, heap);
					calCnt(run.ev, calCarried(player, kSugarId) > 0 ? "sugarTaken" : "sugarRefused")++;
					run.nextActMs = now + uniform_random(700, 1200);
					break;
				}
				case Job::SUGAR_THROW: {
					const auto sugar = g_game().findItemOfType(player, kSugarId, true, -1);
					if (sugar) {
						Position from;
						uint8_t fromStack = 0;
						g_game().internalGetPosition(sugar, from, fromStack);
						Position to = here;
						for (int32_t d = 0; d < 8; ++d) {
							const Position p(here.x + (d % 3) - 1, here.y + (d / 3) - 1, here.z);
							if (p != here && calInBox(kVatBox, p) && calStandable(p, nullptr)) {
								to = p;
								break;
							}
						}
						g_game().playerMoveItem(player, from, kSugarId, fromStack, to, 1, sugar, nullptr);
						calCnt(run.ev, "sugar")++;
						run.calJobs++;
					}
					run.nextActMs = now + uniform_random(700, 1200);
					break;
				}
				case Job::WATER_FILL: {
					std::shared_ptr<Item> f = calItemOn(goal, 1923);
					if (!f) {
						f = calItemOn(goal, 1925);
					}
					calUseWith(player, bucket, goal, f, nullptr);
					calCnt(run.ev, "bucketsFilled")++;
					run.nextActMs = now + uniform_random(800, 1300);
					break;
				}
				case Job::WATER_POUR: {
					const auto tile = g_game().map.getTile(here);
					calUseWith(player, bucket, here, tile ? tile->getGround() : nullptr, nullptr);
					calCnt(run.ev, "water")++;
					run.calJobs++;
					run.nextActMs = now + uniform_random(800, 1300);
					break;
				}
				default:
					break;
			}
			return true;
		}
		case Act::SEARCH: {
			if (job == Job::WAIT || goal.x == 0) {
				// off the vat, out of the way, until there is work (the pause, the berries filling up)
				if (onVat && !s_cal.avTiles.empty()) {
					eventCalWalk(bot, run, player, kCellarArrival, 1);
				}
				return true;
			}
			if (job == Job::TREAD) {
				// a busy vat: somebody it may not pass in the way -> another free tile at once (no give-up)
				if (eventCrowdStep(bot, run, player, goal, reach, "vat", true) == CrowdStep::REPICK) {
					if (run.calIdx >= 0) {
						run.calSkip.push_back(run.calIdx);
					}
					run.calIdx = -1;
					eventCrowdReset(run);
					bot.hasWalkTarget = false;
					return true;
				}
				if (now - run.calSinceMs > 30000) {
					eventCalGiveUp(bot, run, goal, reach, "tileUnreachable");
					return true;
				}
			}
			eventCalWalk(bot, run, player, goal, reach);
			return true;
		}
		default:
			return true;
	}
}

// ---- The Colours of Magic: envelope -> mark yourself -> a player of another colour (The Colours of Magic) ----
bool BotEngine::eventCalColours(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, botevent::Ctx &c) {
	const int64_t now = OTSYS_TIME();
	const Position here = player->getPosition();
	const int32_t occ = calOcc(4);
	const auto &me = calPlayerRec(player, bot.guid, "colours_of_magic", "me", run.calDirty ? 0 : 5000);
	run.calDirty = false;
	const bool joined = me.found && static_cast<int32_t>(me.n("joinedOcc")) == occ && occ != 0;
	const int32_t mark = me.found ? botevent::cal::colourFrom(me.s("mark")) : -1;
	if (joined && !run.calLeft) {
		run.calLeft = true;
		run.calJobs++;
		calCnt(run.ev, "joins")++;
		calCnt(run.ev, me.s("wizard") == "orange" ? "joinOrange" : (me.s("wizard") == "green" ? "joinGreen" : "joinViolet"))++;
		botlog::debug("[EVENT] cal colours-joined bot='{}' guid={} wizard={} sec={}", bot.name, bot.guid, me.s("wizard"), (now - run.joinedMs) / 1000);
		castLog(bot, fmt::format("EVENT: joined the {} wizard", me.s("wizard")));
	}
	std::shared_ptr<Item> full, used;
	for (int32_t i = 0; i < 3; ++i) {
		full = full ? full : g_game().findItemOfType(player, kFullPowder[i], true, -1);
		used = used ? used : g_game().findItemOfType(player, kUsedPowder[i], true, -1);
	}
	auto envelope = g_game().findItemOfType(player, kEnvelopeId, true, -1);
	if (!joined && mark < 0 && !full && !used && !envelope && !run.calHauled) {
		run.calHauled = true;
		// 7.5 % per kill of the envelope creatures (colours_of_magic.lua ENVELOPE_CHANCE): one from the bot's hunts
		if (calGive(player, kEnvelopeId, 1) == 1) {
			calCnt(run.ev, "hauled")++;
			envelope = g_game().findItemOfType(player, kEnvelopeId, true, -1);
		}
	}
	// a marked character of another colour in view (the core's records: the powder use reads the same)
	std::shared_ptr<Player> target;
	if (!joined && mark >= 0 && used) {
		int32_t best = INT32_MAX;
		for (const auto &sp : Spectators().find<Player>(here, false, 7, 7, 5, 5)) {
			const auto p = sp->getPlayer();
			if (!p || p == player || p->isRemoved() || p->getPosition().z != here.z || p->isInGhostMode() || p->isAccessPlayer()) {
				continue;
			}
			if (std::find(run.calSkip.begin(), run.calSkip.end(), static_cast<int32_t>(p->getGUID())) != run.calSkip.end()) {
				continue;
			}
			const auto &tr = calPlayerRec(p, p->getGUID(), "colours_of_magic", "me", 15000);
			const bool tJoined = tr.found && static_cast<int32_t>(tr.n("joinedOcc")) == occ;
			const int32_t tMark = tr.found ? botevent::cal::colourFrom(tr.s("mark")) : -1; // as the core's markOf reads it (any occurrence)
			if (botevent::cal::canTag(mark, tMark, tJoined) && evCheb(p->getPosition(), here) < best) {
				best = evCheb(p->getPosition(), here);
				target = p;
			}
		}
	}
	const bool selfJob = !joined && (envelope || (full && mark < 0));
	c.calDone = run.calLeft;
	c.calWork = selfJob || (target && evCheb(target->getPosition(), here) <= 2);
	const auto act = eventCalDecide(bot, run, c,
	                                fmt::format("mark={} envelope={} full={} used={} target='{}'", botevent::cal::colourName(mark), envelope ? 1 : 0, full ? 1 : 0, used ? 1 : 0,
	                                            target ? target->getName() : "-")
	                                    .c_str());
	switch (act) {
		case Act::PLAY: {
			if (envelope) {
				calUseCarried(player, envelope);
				calCnt(run.ev, "envelopes")++;
			} else if (full && mark < 0) {
				calUseCarried(player, full); // marks the bot (+10 points)
				calCnt(run.ev, "marks")++;
				run.calDirty = true;
				botlog::debug("[EVENT] cal colours-mark bot='{}' guid={} powder={}", bot.name, bot.guid, full->getID());
			} else if (target) {
				calUseWith(player, used, target->getPosition(), nullptr, target);
				calCnt(run.ev, "tags")++;
				run.calDirty = true;
				if (++run.calTries >= 2) {
					run.calSkip.push_back(static_cast<int32_t>(target->getGUID())); // refused twice: someone else
					run.calTries = 0;
				}
				botlog::debug("[EVENT] cal colours-tag bot='{}' guid={} mark={} target='{}' real={}", bot.name, bot.guid, botevent::cal::colourName(mark), target->getName(),
				                calRealPlayer(target) ? 1 : 0);
			}
			run.nextActMs = now + uniform_random(1200, 2200);
			return true;
		}
		case Act::SEARCH: {
			if (target) {
				eventCalWalk(bot, run, player, target->getPosition(), 1);
				return true;
			}
			if (mark >= 0 && !run.calSaid) {
				run.calSaid = true;
				// the crowd round a fan calls out its colour (own wording)
				static const char* kNeed[3] = { "marked red, need yellow or blue!", "marked yellow, anyone red or blue?", "blue here, need red or yellow" };
				botSayLocal(player, kNeed[mark]);
			}
			// wait round the fan for someone of another colour: a free tile 2-4 off the fan, a new one now and then
			const Position fan = kCmFanPos[std::min<size_t>(run.site, 2)];
			if (run.calPos.x == 0 || now - run.calSinceMs > 45000 || (run.calPos != here && !calStandable(run.calPos, player))) {
				run.calSinceMs = now;
				run.calPos = {};
				for (int32_t i = 0; i < 10 && run.calPos.x == 0; ++i) {
					const Position p(fan.x + uniform_random(-4, 4), fan.y + uniform_random(-4, 4), fan.z);
					if (evCheb(p, fan) >= 2 && calStandable(p, player)) {
						run.calPos = p;
					}
				}
			}
			if (run.calPos.x != 0) {
				eventCalWalk(bot, run, player, run.calPos, 0);
			}
			return true;
		}
		default:
			return true;
	}
}

// ---- Demon's Lullaby: the Demon Mother's infant and its 20 wishes (the official Demon's Lullaby quest details)
// A bot that joins does every wish a player does. At the run's start an awake infant is used where the bot stands
// (the core picks the wish), and the wish decides the site: the food / tools / drum where the bot stands (DL_SITE_HERE),
// the sand and a kiss at the Demon Mother, every other wish at one of its kDlWish sites (a trip). There the bot finds
// its target (a place, a creature, a map item), makes the infant attentive (a plain use) and fulfils the wish with the
// core's own use / use-with. A fulfilled wish sends the infant to sleep (20 h on Global): the run ends and a later
// run wakes it. A kiss needs another infant: a helper bot at the Demon Mother puts its own infant down next to the
// kisser and picks it up again.
namespace {
	bool dlPlaceOk(DlPlace p, const Position &pos) {
		switch (p) {
			case DlPlace::SHIP:
				return calInBox(kDlShipBox, pos);
			case DlPlace::DRACONIA:
				return calInBox(kDlDraconiaBox, pos);
			case DlPlace::SANTA:
				return calInBox(kDlSantaBox, pos);
			case DlPlace::SNOW:
				return lower(Item::items[calGroundId(pos)].name) == "snow";
			case DlPlace::LAVA:
				// demons_lullaby.lua PLACES.lava: any of the 8 neighbours carries lava (ground or item)
				for (int32_t dx = -1; dx <= 1; ++dx) {
					for (int32_t dy = -1; dy <= 1; ++dy) {
						if (dx == 0 && dy == 0) {
							continue;
						}
						const Position n(static_cast<uint16_t>(pos.x + dx), static_cast<uint16_t>(pos.y + dy), pos.z);
						const auto tile = g_game().map.getTile(n);
						if (!tile) {
							continue;
						}
						if (const auto g = tile->getGround(); g && lower(Item::items[g->getID()].name) == "lava") {
							return true;
						}
						if (const auto* items = tile->getItemList()) {
							for (const auto &it : *items) {
								if (it && lower(Item::items[it->getID()].name) == "lava") {
									return true;
								}
							}
						}
					}
				}
				return false;
			default:
				return false;
		}
	}
	// A use from here reaches `to` (Actions::canUseFar: 7 x 5, same floor, line of sight).
	bool dlInUseReach(const Position &from, const Position &to) {
		return from.z == to.z && std::abs(from.x - to.x) <= 7 && std::abs(from.y - to.y) <= 5 && g_game().canThrowObjectTo(from, to, SightLine_CheckSightLine);
	}
	bool dlNameIs(const std::string &n, const std::array<const char*, 2> &names) {
		const std::string l = lower(n);
		return std::ranges::any_of(names, [&](const char* x) { return x && l == x; });
	}
} // namespace

bool BotEngine::eventCalLullabyStart(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player) {
	run.site = DL_SITE_MOTHER;
	if (!player) {
		return true;
	}
	const int64_t nowTs = static_cast<int64_t>(std::time(nullptr));
	const int32_t occ = calOcc(5);
	calPlayerRecDirty(bot.guid);
	auto b = calPlayerRec(player, bot.guid, "demons_lullaby", "baby", 0);
	auto infant = dlCarriedInfant(player);
	auto stateOf = [&]() {
		const bool cur = b.found && static_cast<int32_t>(b.n("occ")) == occ;
		return botevent::cal::infantState(cur && b.n("got") != 0, cur && b.n("returned") != 0, infant != nullptr, cur ? static_cast<int64_t>(b.n("sleepUntil")) : 0,
		                                  cur ? static_cast<int32_t>(b.n("wish")) : 0, cur ? static_cast<int32_t>(b.n("points")) : 0, nowTs);
	};
	auto st = stateOf();
	bool heard = false;
	for (int32_t use = 0; use < 2 && st == botevent::cal::Infant::AWAKE && infant; ++use) {
		// hear the wish where the bot stands (the core's own use picks it; a sleeping infant whose sleep is over wakes
		// on the first use and wishes on the second), then go where the wish leads
		calUseCarried(player, infant);
		calCnt(run.ev, "infantUses")++;
		calPlayerRecDirty(bot.guid);
		b = calPlayerRec(player, bot.guid, "demons_lullaby", "baby", 0);
		infant = dlCarriedInfant(player);
		st = stateOf();
		heard = st == botevent::cal::Infant::WISH;
	}
	const bool cur = b.found && static_cast<int32_t>(b.n("occ")) == occ;
	const int32_t wish = cur ? static_cast<int32_t>(b.n("wish")) : 0;
	const auto w = botevent::cal::wishOf(wish);
	if (heard) {
		calCnt(run.ev, "wishesHeard")++;
		calCnt(run.ev, botevent::cal::wishFar(w.plan) ? "wishFar" : "wishHere")++;
		botlog::debug("[EVENT] cal lullaby-wish bot='{}' guid={} wish={} plan={} points={} where=start", bot.name, bot.guid, w.key, botevent::cal::wishPlanName(w.plan),
		                cur ? static_cast<int32_t>(b.n("points")) : 0);
	}
	const char* siteName = kDlSite.name;
	if (st == botevent::cal::Infant::WISH) {
		if (botevent::cal::wishOnTheSpot(w.plan)) {
			const Position here = player->getPosition();
			run.calHere = botevent::Site { "where it stands", bot.townId, { here.x - 30, here.y - 30, here.x + 30, here.y + 30, std::max(0, here.z - 1), std::min(15, here.z + 1) }, 0, toPt(here), 40, 0, {} };
			run.site = DL_SITE_HERE;
			siteName = run.calHere.name;
		} else if (botevent::cal::wishFar(w.plan)) {
			const int32_t i = dlPickWishSite(bot, wish, static_cast<int32_t>(bot.cachedLevel));
			if (i < 0) {
				calCnt(run.ev, "wishBlocked")++;
				botlog::debug("[EVENT] cal lullaby-blocked bot='{}' guid={} wish={} lvl={} (no site of its level left)", bot.name, bot.guid, w.key, bot.cachedLevel);
				return false;
			}
			run.site = static_cast<uint8_t>(i + 1);
			siteName = kDlWish[i].site.name;
			calCnt(run.ev, fmt::format("site_{}", kDlWish[i].wish).c_str())++;
		}
	}
	run.calStep = static_cast<uint8_t>(st);
	run.calPrev = wish;
	botlog::debug("[EVENT] cal lullaby-start bot='{}' guid={} infant={} wish={} plan={} site={} '{}'", bot.name, bot.guid, botevent::cal::infantName(st), w.key,
	                botevent::cal::wishPlanName(w.plan), run.site, siteName);
	return true;
}

// After a run that ended normally: does the infant have work at another site right now (a wish, the pleased infant to
// return)? At most DL_CHAIN_MAX runs follow one another (a guard: a run that keeps ending without progress).
bool BotEngine::eventCalLullabyNext(BotState &bot, const std::shared_ptr<Player> &player, const std::string &why) {
	if (!player || bot.hibernated || why == "event_over" || why == "off" || why == "command" || why == "hibernate" || why == "death") {
		s_cal.dlChain.erase(bot.guid);
		return false;
	}
	const int64_t nowTs = static_cast<int64_t>(std::time(nullptr));
	calPlayerRecDirty(bot.guid);
	const auto &b = calPlayerRec(player, bot.guid, "demons_lullaby", "baby", 0);
	const bool cur = b.found && static_cast<int32_t>(b.n("occ")) == calOcc(5);
	const bool carried = dlCarriedInfant(player) != nullptr;
	const int32_t wish = cur ? static_cast<int32_t>(b.n("wish")) : 0;
	const auto st = botevent::cal::infantState(cur && b.n("got") != 0, cur && b.n("returned") != 0, carried, cur ? static_cast<int64_t>(b.n("sleepUntil")) : 0, wish,
	                                           cur ? static_cast<int32_t>(b.n("points")) : 0, nowTs);
	bool next = botevent::cal::infantWork(st, wish) && (st == botevent::cal::Infant::PLEASED || st == botevent::cal::Infant::WISH || st == botevent::cal::Infant::AWAKE);
	int64_t delayMs = 0;
	const int64_t sleepLeft = cur ? static_cast<int64_t>(b.n("sleepUntil")) - nowTs : 0;
	if (!next && st == botevent::cal::Infant::SLEEPING && carried && sleepLeft > 0 && sleepLeft <= DL_SLEEP_WAIT_SEC) {
		// a short sleep is waited out, as a player waits for it (20 h on Global: never; the next join roll wakes it)
		next = true;
		delayMs = (sleepLeft + uniform_random(3, 20)) * 1000LL;
	}
	if (next && st == botevent::cal::Infant::WISH && botevent::cal::wishFar(botevent::cal::wishOf(wish).plan)) {
		next = dlPickWishSite(bot, wish, static_cast<int32_t>(bot.cachedLevel)) >= 0;
	}
	auto &n = s_cal.dlChain[bot.guid];
	if (!next || ++n > DL_CHAIN_MAX) {
		if (next) {
			calCnt(EventId::LULLABY_INFANT, "chainCap")++;
		}
		s_cal.dlChain.erase(bot.guid);
		return false;
	}
	botlog::debug("[EVENT] cal lullaby-continue bot='{}' guid={} infant={} wish={} chain={} after={} inSec={}", bot.name, bot.guid, botevent::cal::infantName(st),
	                botevent::cal::wishOf(wish).key, n, why, delayMs / 1000);
	s_cal.dlContinue[bot.guid] = OTSYS_TIME() + delayMs;
	return true;
}

bool BotEngine::eventCalLullaby(BotState &bot, EventRun &run, const std::shared_ptr<Player> &player, botevent::Ctx &c) {
	const int64_t now = OTSYS_TIME();
	const int64_t nowTs = static_cast<int64_t>(std::time(nullptr));
	const Position here = player->getPosition();
	const int32_t occ = calOcc(5);
	const auto &b = calPlayerRec(player, bot.guid, "demons_lullaby", "baby", run.calDirty ? 0 : 4000);
	run.calDirty = false;
	const bool cur = b.found && static_cast<int32_t>(b.n("occ")) == occ;
	auto infant = dlCarriedInfant(player); // re-read after a use that transforms it (useAtOnce)
	const int32_t wish = cur ? static_cast<int32_t>(b.n("wish")) : 0;
	const int32_t points = cur ? static_cast<int32_t>(b.n("points")) : 0;
	const auto st = botevent::cal::infantState(cur && b.n("got") != 0, cur && b.n("returned") != 0, infant != nullptr, cur ? static_cast<int64_t>(b.n("sleepUntil")) : 0, wish,
	                                           points, nowTs);
	const auto w = botevent::cal::wishOf(wish);
	const DlWishSite* ws = run.site >= 1 && run.site <= kDlWish.size() ? &kDlWish[run.site - 1] : nullptr;
	// what the core's record says changed since the last tick
	if (st != static_cast<botevent::cal::Infant>(run.calStep)) {
		const auto prev = static_cast<botevent::cal::Infant>(run.calStep);
		if (prev == botevent::cal::Infant::NONE && st != botevent::cal::Infant::NONE && run.calJobs >= 0 && run.calTalkTries > 0) {
			calCnt(run.ev, "infants")++;
		}
		if (prev == botevent::cal::Infant::WISH && (st == botevent::cal::Infant::SLEEPING || st == botevent::cal::Infant::PLEASED || st == botevent::cal::Infant::AWAKE)) {
			calCnt(run.ev, "wishesDone")++;
			calCnt(run.ev, fmt::format("done_{}", botevent::cal::wishOf(run.calPrev).key).c_str())++;
			run.calJobs++;
			botlog::debug("[EVENT] cal lullaby-wish-done bot='{}' guid={} wish={} points={} site={} sec={}", bot.name, bot.guid, botevent::cal::wishOf(run.calPrev).key, points,
			                run.site, (now - run.joinedMs) / 1000);
		}
		if (st == botevent::cal::Infant::WISH) {
			calCnt(run.ev, "wishesHeard")++;
			calCnt(run.ev, botevent::cal::wishFar(w.plan) ? "wishFar" : "wishHere")++;
			run.calPrev = wish;
			botlog::debug("[EVENT] cal lullaby-wish bot='{}' guid={} wish={} plan={} points={}", bot.name, bot.guid, w.key, botevent::cal::wishPlanName(w.plan), points);
		}
		if (st == botevent::cal::Infant::RETURNED && prev == botevent::cal::Infant::PLEASED) {
			calCnt(run.ev, "returned")++;
			run.calJobs++;
			botlog::debug("[EVENT] cal lullaby-returned bot='{}' guid={} sec={}", bot.name, bot.guid, (now - run.joinedMs) / 1000);
		}
		run.calStep = static_cast<uint8_t>(st);
		run.calTries = 0;
		run.calSearchMs = 0;
	}
	const bool attentive = infant && (infant->getID() == kInfantGreedy || infant->getID() == kInfantKiss) && cur && static_cast<int64_t>(b.n("attentiveUntil")) - nowTs >= 2;

	// ---- the kiss helper: an infant put down for a kisser is picked up again (kissed, the kisser gone, or late) ----
	if (run.calDropPos.x != 0) {
		const auto kr = s_cal.dlKiss.find(run.calHelpFor);
		const bool stillWanted = kr != s_cal.dlKiss.end() && now - kr->second.second < DL_KISS_REQ_MS;
		if (!stillWanted || now - run.calDropMs > DL_DROP_MAX_MS) {
			const auto tile = g_game().map.getTile(run.calDropPos);
			auto mine = run.calDropItem.lock();
			if (mine && (mine->isRemoved() || !tile || mine->getTile() != tile)) {
				mine.reset(); // someone else picked it up
			}
			if (!mine) {
				calCnt(run.ev, "helperLost")++;
				botlog::debug("[EVENT] cal lullaby-helper-lost bot='{}' guid={} at=({},{},{})", bot.name, bot.guid, run.calDropPos.x, run.calDropPos.y, run.calDropPos.z);
				run.calDropPos = {};
				run.calDropItem.reset();
				run.calHelpFor = 0;
			} else if (here.z != run.calDropPos.z || evCheb(here, run.calDropPos) > 1) {
				goTo(bot, run.calDropPos, 1);
				return true;
			} else {
				const auto rv = g_game().internalMoveItem(tile, player, INDEX_WHEREEVER, mine, 1, nullptr, 0, player);
				calCnt(run.ev, rv == RETURNVALUE_NOERROR ? "helperPickedUp" : "helperPickFail")++;
				botlog::debug("[EVENT] cal lullaby-helper-pickup bot='{}' guid={} rv={} kissed={}", bot.name, bot.guid, static_cast<int>(rv), stillWanted ? 0 : 1);
				if (rv == RETURNVALUE_NOERROR) {
					run.calDropPos = {};
					run.calDropItem.reset();
					run.calHelpFor = 0;
					run.calDirty = true;
				}
				run.nextActMs = now + 1200;
				return true;
			}
		} else {
			c.calDone = false;
			c.calWork = false;
			c.calNeedTalk = false;
			eventCalDecide(bot, run, c, "helper: infant put down");
			if (here.z != run.calDropPos.z || evCheb(here, run.calDropPos) > 1) {
				goTo(bot, run.calDropPos, 1);
			}
			return true;
		}
	}

	const auto mother = calNpc(kMotherPos, "demon mother", 6);
	const bool atMother = mother && mother->getPosition().z == here.z && evCheb(mother->getPosition(), here) <= 3;
	const bool atMotherSite = run.site == DL_SITE_MOTHER;
	const bool needMother = atMotherSite && (st == botevent::cal::Infant::NONE || (st == botevent::cal::Infant::PLEASED && infant && infant->getID() == kInfantPleased));
	// a wish that belongs to another site (forced, or heard on the way): this run is over, the next one goes there
	bool wrongSite = st == botevent::cal::Infant::PLEASED && !atMotherSite; // the Demon Mother takes it back
	if (st == botevent::cal::Infant::WISH) {
		if (ws) {
			wrongSite = std::string_view(ws->wish) != w.key;
		} else if (run.site == DL_SITE_HERE) {
			wrongSite = !botevent::cal::wishOnTheSpot(w.plan);
		} else {
			wrongSite = botevent::cal::wishFar(w.plan); // the food / tools / drum are fine at the Demon Mother too
		}
	}
	// the kiss helper role: nothing of its own to do at the Demon Mother, an infant carried, a kisser near
	uint32_t kisser = 0;
	Position kisserPos;
	if (atMotherSite && infant && !needMother && (st != botevent::cal::Infant::WISH || w.plan != botevent::cal::WishPlan::KISS || wrongSite)) {
		for (const auto &[g, r] : s_cal.dlKiss) {
			if (g != bot.guid && now - r.second < DL_KISS_REQ_MS && r.first.z == here.z && evCheb(r.first, here) <= 12) {
				kisser = g;
				kisserPos = r.first;
				break;
			}
		}
	}
	const bool ownWork = !wrongSite && botevent::cal::infantWork(st, wish) && !(st == botevent::cal::Infant::AWAKE && !atMotherSite);
	c.calDone = (!ownWork && kisser == 0) || run.calTalkTries >= 3 || run.calTries >= 10;
	c.calNeedTalk = needMother && atMother;
	c.calWork = (!needMother && infant != nullptr && ownWork) || kisser != 0;
	if (wrongSite && c.calDone) {
		calCnt(run.ev, "wrongSite")++;
	}
	const auto act = eventCalDecide(bot, run, c,
	                                fmt::format("infant={} wish={} plan={} points={} site={}{}", botevent::cal::infantName(st), w.key, botevent::cal::wishPlanName(w.plan), points, run.site,
	                                            kisser ? " helper" : "")
	                                    .c_str());
	switch (act) {
		case Act::TALK:
			if (run.calTalk.empty() && c.calNeedTalk) {
				run.calTalk = st == botevent::cal::Infant::NONE ? std::vector<std::string> { "hi", "challenge", "yes", "bye" } : std::vector<std::string> { "hi", "baby", "yes", "bye" };
				run.calTalkIdx = 0;
				run.calTalkTries++;
				run.calDirty = true;
				calCnt(run.ev, "motherTalks")++;
			}
			if (!eventCalTalk(bot, run, player, mother)) {
				run.calDirty = true;
			}
			return true;
		case Act::PLAY: {
			run.calDirty = true;
			if (kisser != 0) {
				// put the infant down on a free tile next to this bot and within the kisser's reach
				run.nextActMs = now + uniform_random(900, 1500);
				if (kisserPos.z != here.z || evCheb(kisserPos, here) > 3) {
					goTo(bot, kisserPos, 2);
					return true;
				}
				for (int32_t dx = -1; dx <= 1; ++dx) {
					for (int32_t dy = -1; dy <= 1; ++dy) {
						const Position p(static_cast<uint16_t>(here.x + dx), static_cast<uint16_t>(here.y + dy), here.z);
						const auto tile = g_game().map.getTile(p);
						if ((dx == 0 && dy == 0) || !tile || !calStandable(p, nullptr) || tile->hasFlag(TILESTATE_PROTECTIONZONE) || !dlInUseReach(kisserPos, p)) {
							continue;
						}
						const auto rv = g_game().internalMoveItem(infant->getParent(), tile, INDEX_WHEREEVER, infant, 1, nullptr, 0, player);
						botlog::debug("[EVENT] cal lullaby-helper-drop bot='{}' guid={} for={} at=({},{},{}) rv={}", bot.name, bot.guid, kisser, p.x, p.y, p.z, static_cast<int>(rv));
						if (rv == RETURNVALUE_NOERROR) {
							calCnt(run.ev, "helperDrops")++;
							run.calDropPos = p;
							run.calDropItem = infant;
							run.calDropMs = now;
							run.calHelpFor = kisser;
							return true;
						}
					}
				}
				calCnt(run.ev, "helperNoTile")++;
				return true;
			}
			run.nextActMs = now + uniform_random(1300, 2300);
			// the bot's own infant: first get to the wish's target, then make it attentive, then fulfil
			Position usePos;
			std::shared_ptr<Item> useItem;
			std::shared_ptr<Creature> useCreature;
			bool inPlace = true; // positioned for the wish (or the wish needs no place)
			if (st == botevent::cal::Infant::WISH) {
				switch (w.plan) {
					case botevent::cal::WishPlan::PLACE_HERE:
						if (lower(Item::items[calGroundId(here)].name) != "sand") {
							inPlace = false;
							for (int32_t i = 0; i < 12; ++i) {
								const Position p(here.x + uniform_random(-4, 4), here.y + uniform_random(-4, 4), here.z);
								if (lower(Item::items[calGroundId(p)].name) == "sand" && calStandable(p, player)) {
									eventCalWalk(bot, run, player, p, 0);
									break;
								}
							}
						}
						break;
					case botevent::cal::WishPlan::PLACE:
						if (ws && !dlPlaceOk(ws->place, here)) {
							inPlace = false;
							// the nearest standable tile of the place round the bot (rings out to 12)
							Position best;
							for (int32_t r = 1; r <= 12 && best.x == 0; ++r) {
								for (int32_t dx = -r; dx <= r && best.x == 0; ++dx) {
									for (int32_t dy = -r; dy <= r; ++dy) {
										if (std::max(std::abs(dx), std::abs(dy)) != r) {
											continue;
										}
										const Position p(static_cast<uint16_t>(here.x + dx), static_cast<uint16_t>(here.y + dy), here.z);
										if (calStandable(p, player) && dlPlaceOk(ws->place, p)) {
											best = p;
											break;
										}
									}
								}
							}
							eventCalWalk(bot, run, player, best.x != 0 ? best : toPos(ws->site.stand), 0);
						}
						break;
					case botevent::cal::WishPlan::CREATURE: {
						std::shared_ptr<Creature> nearest;
						int32_t nd = INT32_MAX;
						for (const auto &cr : Spectators().find<Creature>(here, false, 10, 10, 8, 8)) {
							if (!cr || cr->isRemoved() || cr->getPlayer() || cr->getHealth() <= 0 || cr->getPosition().z != here.z || !ws || !dlNameIs(cr->getName(), ws->names)) {
								continue;
							}
							const int32_t d = evCheb(cr->getPosition(), here);
							if (d < nd) {
								nd = d;
								nearest = cr;
							}
						}
						if (nearest && dlInUseReach(here, nearest->getPosition())) {
							useCreature = nearest;
							usePos = nearest->getPosition();
						} else if (nearest) {
							inPlace = false;
							goTo(bot, nearest->getPosition(), 2);
						} else {
							inPlace = false;
							// none in view: the hunt's patrol rows (a dragon lair), else round the stand
							const HuntScript* hs = nullptr;
							for (const auto &s : huntScripts_) {
								if (ws && ws->patrolHunt != 0 && s.id == ws->patrolHunt) {
									hs = &s;
									break;
								}
							}
							if (player->listWalkDir.empty() && !bot.hasWalkTarget) {
								Position goal = ws ? toPos(ws->site.stand) : here;
								if (hs && !hs->patrolWaypoints.empty()) {
									goal = hs->patrolWaypoints[static_cast<size_t>(uniform_random(0, static_cast<int32_t>(hs->patrolWaypoints.size()) - 1))].pos;
								} else if (ws) {
									goal = Position(static_cast<uint16_t>(ws->site.stand.x + uniform_random(-12, 12)), static_cast<uint16_t>(ws->site.stand.y + uniform_random(-12, 12)),
									                static_cast<uint8_t>(ws->site.stand.z));
								}
								eventCalWalk(bot, run, player, goal, 1);
							}
						}
						break;
					}
					case botevent::cal::WishPlan::MAP_ITEM:
					case botevent::cal::WishPlan::MAP_FEED: {
						Position best;
						std::shared_ptr<Item> bestItem;
						int32_t bd = INT32_MAX;
						for (int32_t dx = -10; dx <= 10 && ws; ++dx) {
							for (int32_t dy = -10; dy <= 10; ++dy) {
								const Position p(static_cast<uint16_t>(here.x + dx), static_cast<uint16_t>(here.y + dy), here.z);
								std::shared_ptr<Item> it;
								for (const uint16_t id : ws->items) {
									it = it ? it : (id ? calItemOn(p, id) : nullptr);
								}
								if (it) {
									// a creature on the tile would be the use's target (STACKPOS_USETARGET), not the item
									const auto tile = g_game().map.getTile(p);
									if (!tile || tile->getTopVisibleCreature(player)) {
										it = nullptr;
									}
								}
								const int32_t d = std::max(std::abs(dx), std::abs(dy));
								if (it && d < bd) {
									bd = d;
									best = p;
									bestItem = it;
								}
							}
						}
						if (bestItem && dlInUseReach(here, best)) {
							useItem = bestItem;
							usePos = best;
						} else {
							inPlace = false;
							if (bestItem) {
								goTo(bot, best, 1);
							} else if (player->listWalkDir.empty() && !bot.hasWalkTarget && ws) {
								eventCalWalk(bot, run, player,
								             Position(static_cast<uint16_t>(ws->site.stand.x + uniform_random(-6, 6)), static_cast<uint16_t>(ws->site.stand.y + uniform_random(-6, 6)),
								                      static_cast<uint8_t>(ws->site.stand.z)),
								             1);
							}
						}
						break;
					}
					case botevent::cal::WishPlan::KISS: {
						// another infant on the ground within reach (a helper's), else ask for one and wait by the Demon Mother
						for (int32_t dx = -7; dx <= 7 && !useItem; ++dx) {
							for (int32_t dy = -5; dy <= 5 && !useItem; ++dy) {
								const Position p(static_cast<uint16_t>(here.x + dx), static_cast<uint16_t>(here.y + dy), here.z);
								const auto tile = g_game().map.getTile(p);
								if (!tile || !tile->getItemList() || !dlInUseReach(here, p)) {
									continue;
								}
								if (tile->getTopVisibleCreature(player)) {
									continue; // the use would target the creature standing on it
								}
								for (const auto &it : *tile->getItemList()) {
									if (it && dlIsInfant(it->getID()) && it != infant) {
										useItem = it;
										usePos = p;
										break;
									}
								}
							}
						}
						if (!useItem) {
							inPlace = false;
							s_cal.dlKiss[bot.guid] = { here, now };
							if (!atMother && mother) {
								eventCalWalk(bot, run, player, mother->getPosition(), 3);
							}
							if (run.calSearchMs == 0) {
								run.calSearchMs = now;
								botlog::debug("[EVENT] cal lullaby-kiss-wait bot='{}' guid={} at=({},{},{})", bot.name, bot.guid, here.x, here.y, here.z);
							}
						}
						break;
					}
					default:
						break;
				}
			}
			if (!inPlace) {
				// the search for the wish's target, bounded (a site with nothing found is given up for everybody after 3)
				if (run.calSearchMs == 0) {
					run.calSearchMs = now;
				} else if (now - run.calSearchMs > (w.plan == botevent::cal::WishPlan::KISS ? DL_KISS_WAIT_MS : DL_SEARCH_MS)) {
					if (ws) {
						s_cal.dlBad[run.site - 1]++;
						eventCalSkip(bot, run, "wishSiteNoTarget");
						botlog::debug("[EVENT] cal lullaby-site-giveup bot='{}' guid={} wish={} site='{}' strikes={}", bot.name, bot.guid, w.key, ws->site.name, s_cal.dlBad[run.site - 1]);
					} else {
						eventCalSkip(bot, run, w.plan == botevent::cal::WishPlan::KISS ? "kissNoHelper" : "wishNoTarget");
					}
					s_cal.dlKiss.erase(bot.guid);
					eventCalLeave(bot, run, "wish_no_target");
				}
				return true;
			}
			if (st != botevent::cal::Infant::WISH || !attentive || w.plan == botevent::cal::WishPlan::PLACE_HERE || w.plan == botevent::cal::WishPlan::PLACE) {
				// plain use: wakes it, makes it tell its wish / listen again, makes it pleased, or (attentive at the place) the place wish
				calUseCarried(player, infant);
				run.calTries++;
				calCnt(run.ev, "infantUses")++;
				// a creature / map target in reach right now: it listens at once (the core's use made it attentive), so
				// the use-with follows in the same moment, before the target moves off or dies (fire devils attack)
				infant = dlCarriedInfant(player);
				const bool listens = infant && st == botevent::cal::Infant::WISH && (useCreature || useItem) && w.plan != botevent::cal::WishPlan::PLACE
					&& w.plan != botevent::cal::WishPlan::PLACE_HERE && (infant->getID() == kInfantGreedy || infant->getID() == kInfantKiss);
				if (!listens) {
					return true;
				}
				calCnt(run.ev, "useAtOnce")++;
			}
			// attentive: fulfil it with the core's use-with
			switch (w.plan) {
				case botevent::cal::WishPlan::FEED:
				case botevent::cal::WishPlan::TOOL:
				case botevent::cal::WishPlan::CARRY: {
					auto item = g_game().findItemOfType(player, w.item, true, -1);
					if (!item && !run.calTool) {
						run.calTool = true;
						// the food a player carries / buys (ham, worms, cheese: up to 7 bites), the tool or the war drum from a shop
						calGive(player, w.item, w.plan == botevent::cal::WishPlan::FEED ? 7 : 1);
						calCnt(run.ev, "bought")++;
						item = g_game().findItemOfType(player, w.item, true, -1);
					}
					if (!item) {
						calCnt(run.ev, "noItem")++;
						run.calTries = 10;
						return true;
					}
					if (w.plan == botevent::cal::WishPlan::TOOL) {
						calUseWith(player, item, Position(0xFFFF, 0, 0), infant, nullptr);
					} else {
						calUseWith(player, infant, Position(0xFFFF, 0, 0), item, nullptr);
					}
					calCnt(run.ev, w.plan == botevent::cal::WishPlan::FEED ? "feeds" : (w.plan == botevent::cal::WishPlan::TOOL ? "toolUses" : "carryUses"))++;
					break;
				}
				case botevent::cal::WishPlan::CREATURE:
					calUseWith(player, infant, usePos, nullptr, useCreature);
					calCnt(run.ev, "creatureUses")++;
					break;
				case botevent::cal::WishPlan::MAP_ITEM:
				case botevent::cal::WishPlan::MAP_FEED:
				case botevent::cal::WishPlan::KISS:
					calUseWith(player, infant, usePos, useItem, nullptr);
					calCnt(run.ev, w.plan == botevent::cal::WishPlan::KISS ? "kissUses" : "mapUses")++;
					if (w.plan == botevent::cal::WishPlan::KISS) {
						s_cal.dlKiss.erase(bot.guid);
					}
					break;
				default:
					break;
			}
			run.calTries++;
			return true;
		}
		case Act::SEARCH:
			if (run.calSinceMs == 0) {
				run.calSinceMs = now;
			}
			if (needMother && !mother && now - run.calSinceMs > 30000) {
				eventCalSkip(bot, run, "npcAbsent");
				eventCalLeave(bot, run, "npc_absent");
				return true;
			}
			eventCalWalk(bot, run, player, mother ? mother->getPosition() : kMotherPos, 2);
			return true;
		default:
			return true;
	}
}

// The way out. Cormaya (Spring): back to the tower edge, then leg 2157 (Pemaret 'edron'). The cellar: Gruffy (perform
// keeps the run until he moves it). Bewitched: up and home to Venore. The rest ends where it stands.
bool BotEngine::eventCalLeaveStep(BotState &bot, EventRun &run) {
	const auto* site = eventCalSite(run);
	auto &t = run.leaveTries;
	if (run.ev == EventId::VINTAGE_CELLAR && calInBox(kCellarBox, bot.currentPos)) {
		run.phase = Phase::PERFORM; // Gruffy's transport, from perform
		run.calLeft = true;
		return true;
	}
	if (site && site->backScriptId != 0 && site->region.contains(toPt(bot.currentPos)) && t.script < botevent::MAX_SCRIPT_TRIES) {
		// the first row of the way back: Cormaya's tower edge (leg 2157), the cauldron (2194), the Demon Mother (2196)
		Position start = run.ev == EventId::SPRING_NESTS ? toPos(kSpCormayaBackStart) : toPos(site->stand);
		if (run.ev == EventId::LULLABY_INFANT) {
			// a Lullaby wish site shares its way back (the desert cave: 2196 from the Demon Mother; Vega: 2198 from
			// the landing): the back leg's own first row
			for (const auto &hs : huntScripts_) {
				if (hs.id == site->backScriptId && !hs.travelToWaypoints.empty()) {
					start = hs.travelToWaypoints.front().pos;
					break;
				}
			}
		}
		if ((bot.currentPos.z != start.z || evCheb(bot.currentPos, start) > 6) && t.walk < botevent::MAX_WALK_TRIES) {
			t.walk++;
			eventWalkTo(bot, run, start);
			return true;
		}
		if (eventStartLeg(bot, run, Leg::SCRIPT, *site, true)) {
			return true;
		}
	}
	if (site && site->home.x != 0 && (bot.currentPos.z != site->home.z || evCheb(bot.currentPos, toPos(site->home)) > 10) && evCheb(bot.currentPos, toPos(site->home)) < 300
	    && t.walk < botevent::MAX_WALK_TRIES) {
		t.walk++;
		eventWalkTo(bot, run, toPos(site->home));
		return true;
	}
	endEventRun(bot, run.lastAct.empty() ? "left" : run.lastAct.c_str(), false);
	return false;
}

void BotEngine::eventCalEnd(BotState &bot, EventRun &run, const std::string &why, bool abort) {
	calCnt(run.ev, abort ? "aborts" : "ends")++;
	botlog::debug("[EVENT] cal end bot='{}' guid={} ev={} reason={} abort={} jobs={} fails={} kills={} sec={} at=({},{},{})", bot.name, bot.guid,
	                botevent::eventName(run.ev), why, abort ? 1 : 0, run.calJobs, run.calFails, run.kills, (OTSYS_TIME() - run.joinedMs) / 1000, bot.currentPos.x,
	                bot.currentPos.y, bot.currentPos.z);
	calPlayerRecDirty(bot.guid);
	if (run.ev == EventId::LULLABY_INFANT) {
		s_cal.dlKiss.erase(bot.guid);
		// a wish site the bot could not get to or out of: a strike for the site (3 = no bot is sent there again)
		if (abort && run.site >= 1 && run.site <= kDlWish.size() && (why == "stuck" || why == "displaced" || why == "travel_fail" || why == "no_route")) {
			s_cal.dlBad[run.site - 1]++;
			botlog::debug("[EVENT] cal lullaby-site-strike bot='{}' guid={} site='{}' reason={} strikes={}", bot.name, bot.guid, kDlWish[run.site - 1].site.name, why,
			                s_cal.dlBad[run.site - 1]);
		}
		// an infant a kiss helper still has on the ground: back into its bag (the run is over before it walked back)
		if (const auto it = run.calDropItem.lock(); it && !it->isRemoved() && !bot.hibernated) {
			if (const auto player = bot.getPlayer(); player && it->getTile()) {
				const auto rv = g_game().internalMoveItem(it->getTile(), player, INDEX_WHEREEVER, it, 1, nullptr, 0, player);
				calCnt(run.ev, "helperEndPickup")++;
				botlog::debug("[EVENT] cal lullaby-helper-end-pickup bot='{}' guid={} rv={}", bot.name, bot.guid, static_cast<int>(rv));
			}
		}
		run.calDropItem.reset();
		run.calDropPos = {};
	}
	// a bot whose run ends in the cellar on an abort: where Gruffy would have put it (the cellar has no other way out)
	if (run.ev == EventId::VINTAGE_CELLAR && abort && why != "death" && calInBox(kCellarBox, bot.currentPos)) {
		const auto player = bot.hibernated ? nullptr : bot.getPlayer();
		if (!player) {
			bot.currentPos = kThaisArrival;
			bot.lastPos = kThaisArrival;
			syncTownIdToPos(bot);
			return;
		}
		const bool moved = botEngineTeleport("vintage_home", player, kThaisArrival, false) == RETURNVALUE_NOERROR;
		calCnt(run.ev, "strandHome")++;
		botlog::debug("[EVENT] cal vintage strand-home bot='{}' guid={} reason={} ok={}", bot.name, bot.guid, why, moved ? 1 : 0);
		if (moved) {
			g_game().addMagicEffect(kThaisArrival, CONST_ME_TELEPORT);
			bot.currentPos = player->getPosition();
			bot.lastPos = bot.currentPos;
			bot.hasWalkTarget = false;
			clearPlannerWalk(bot.guid);
			syncTownIdToPos(bot);
		}
	}
}

// =============================================================================================
// Leave: the way back, then the normal next-task roll
// =============================================================================================

// crystal #88: the Fury Dungeon's one floor change, as the gate step does it: a same-floor walk to a free tile
// beside the hole (z13) / the stairs (z14), then one step onto it; the core's floor change does the rest.
// The cross-floor planner walk it replaces stalled next to the landing in 7 of 36 scale-wave runs. Offline
// (botnavsim, Crystal dump): landing -> beside the hole 15 tiles, hole -> stand 19, patrol rooms -> beside the
// stairs <= 60, stairs -> landing 15, every stall position of the wave -> the hole / stairs <= 13; the hole and
// the stairs zroute PASS (.work/fix88).
bool BotEngine::eventFuryFloorStep(BotState &bot, EventRun &run, bool down) {
	if (run.ev != EventId::FURY_GATES || run.fcTries >= FURY_FC_MAX_TRIES) {
		return false;
	}
	const Position &fc = down ? kFuryHole : kFuryStairs;
	if (bot.currentPos.z != fc.z || !kFuryDungeon.contains(toPt(bot.currentPos))) {
		return false;
	}
	const auto player = bot.getPlayer();
	if (!player) {
		return false;
	}
	const int64_t now = OTSYS_TIME();
	if (now < run.nextWalkMs) {
		return true; // a short walk or the last step is still settling
	}
	run.leg = Leg::STUCK; // nothing else drives the bot meanwhile
	const int32_t d = evCheb(fc, bot.currentPos);
	if (d > 1) {
		if (run.fcWalkMs == 0 || now - run.fcWalkMs > 3 * FURY_FC_WALK_MS) {
			run.fcWalkMs = now; // a fresh walk (or one left long ago: the bot was elsewhere in between)
		}
		if (now - run.fcWalkMs > FURY_FC_WALK_MS) {
			run.fcTries++;
			run.fcWalkMs = now;
			s_guards.furyFcFails++;
			botlog::debug("[EVENT] fury-fc bot='{}' guid={} dir={} walk-timeout at=({},{},{}) dist={} try={}", bot.name, bot.guid, down ? "down" : "up",
			                bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, d, run.fcTries);
			if (!player->listWalkDir.empty()) {
				player->listWalkDir.clear();
				player->stopEventWalk();
			}
		}
		if (player->listWalkDir.empty()) {
			bot.hasWalkTarget = false;
			clearPlannerWalk(bot.guid);
			goTo(bot, fc, 1); // same floor: a plain path to any free tile beside it
		}
		run.nextWalkMs = now + 1000;
		return true;
	}
	if (!player->listWalkDir.empty()) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	const Position from = bot.currentPos;
	const ReturnValue ret = g_game().internalMoveCreature(player, getDirectionTo(from, fc, false), FLAG_NOLIMIT);
	const Position landed = player->getPosition();
	const bool moved = landed.z != fc.z;
	if (moved) {
		s_lastZChangeTime[bot.guid] = now; // what the tick's jump detector would do (the position is synced here)
		if (bot.fcState != FloorChangeState::NONE) {
			resetFloorChange(bot);
		} else {
			zForgetBotPlanHistory(bot.guid, "teleport");
		}
		bot.currentPos = landed;
		bot.lastPos = landed;
		run.fcTries = 0;
		run.fcWalkMs = 0;
		(down ? s_guards.furyFcDown : s_guards.furyFcUp)++;
	} else {
		run.fcTries++;
		s_guards.furyFcFails++;
	}
	run.nextWalkMs = now + (moved ? 500 : uniform_random(1500, 2500));
	botlog::debug("[EVENT] fury-fc bot='{}' guid={} dir={} fc=({},{},{}) -> {} from=({},{},{}) landed=({},{},{}) ret={} try={} phase={}", bot.name, bot.guid,
	                down ? "down" : "up", fc.x, fc.y, fc.z, moved ? "ok" : "fail", from.x, from.y, from.z, landed.x, landed.y, landed.z, static_cast<int>(ret),
	                run.fcTries, botevent::phaseName(run.phase));
	return true;
}

bool BotEngine::eventLeaveStep(BotState &bot, EventRun &run) {
	const auto* site = eventSite(run);
	if (!site) {
		endEventRun(bot, "left", false);
		return false;
	}
	if (isOdEvent(run.ev)) {
		return eventOdLeave(bot, run);
	}
	if (run.ev == EventId::LCS_ROUND) {
		return eventLcsLeave(bot, run);
	}
	if (isCalEvent(run.ev)) {
		return eventCalLeaveStep(bot, run);
	}
	const auto bp = toPt(bot.currentPos);
	auto &t = run.leaveTries;
	if ((run.ev == EventId::FURY_GATES || run.ev == EventId::WINTERLIGHT) && site->region.contains(bp)) {
		// Out through a walk-on exit: the Fury Dungeon's archway north of its landing, or Percht Island's boat
		// west of its landing. Walk to the landing, then step on the exit; the core puts the bot at `home`
		// (the gate city's exitPosition / Svargrond's harbour), where the run ends.
		const bool wl = run.ev == EventId::WINTERLIGHT;
		// crystal #88: from z14 the way to the landing is the stairs up, taken as a step (the cross-floor walk-out
		// stalled on z14 in 4 of 36 runs, `exit_stuck` after 827-1212 s).
		if (!wl && bot.currentPos.z == kFuryStairs.z && eventFuryFloorStep(bot, run, false)) {
			return true;
		}
		const Position &exitTile = wl ? kWlBoatBack : kFuryExit;
		const Position &landing = wl ? kWlIslandLanding : kFuryLanding;
		// #58 arm 3: the walk to the island landing stops up to 3 tiles short (33778,31108,7), 4 from the boat.
		const bool atArch = bot.currentPos.z == exitTile.z && evCheb(bot.currentPos, exitTile) <= (wl ? botevent::GATE_FRONT_REACH : 2);
		if (atArch && t.step < botevent::MAX_STEP_TRIES) {
			botevent::Site arch = *site;
			arch.gate = toPt(exitTile);
			eventStartLeg(bot, run, Leg::STEP, arch, true);
			return true;
		}
		if (!atArch && t.walk < botevent::MAX_WALK_TRIES) {
			t.walk++;
			eventWalkTo(bot, run, landing);
			botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-out to=({},{},{}) try={}", bot.name, bot.guid, botevent::eventName(run.ev), landing.x,
			                landing.y, landing.z, t.walk);
			return true;
		}
		if (wl) {
			s_ev.wlExitStuck++;
		}
		endEventRun(bot, "exit_stuck", true); // still inside: the normal recovery takes over
		return false;
	}
	if (site->backScriptId != 0 && site->region.contains(bp) && t.script < botevent::MAX_SCRIPT_TRIES) {
		const Position legStart = toPos(run.ev == EventId::LIGHTBEARER ? kLbBackStart[std::min<uint8_t>(run.site, LB_SITES - 1)]
		                                                                 : (run.ev == EventId::FULL_MOON ? kGrimBackLegStart : (run.ev == EventId::STAMPEDE ? kStampedeBackLegStart : kCakeBackLegStart)));
		if ((bot.currentPos.z != legStart.z || evCheb(bot.currentPos, legStart) > 6) && t.walk < botevent::MAX_WALK_TRIES) {
			t.walk++;
			eventWalkTo(bot, run, legStart);
			botlog::debug("[EVENT] leg bot='{}' guid={} ev={} leg=walk-out to=({},{},{}) try={}", bot.name, bot.guid,
			                botevent::eventName(run.ev), legStart.x, legStart.y, legStart.z, t.walk);
			return true;
		}
		if (eventStartLeg(bot, run, Leg::SCRIPT, *site, true)) {
			return true;
		}
	}
	if (site->home.x != 0 && (bot.currentPos.z != site->home.z || evCheb(bot.currentPos, toPos(site->home)) > 10)
	    && evCheb(bot.currentPos, toPos(site->home)) < 200 && t.walk < botevent::MAX_WALK_TRIES) {
		t.walk++;
		eventWalkTo(bot, run, toPos(site->home));
		return true;
	}
	endEventRun(bot, run.lastAct.empty() ? "left" : run.lastAct.c_str(), false);
	return false;
}

void BotEngine::endEventRun(BotState &bot, const char* reason, bool abort) {
	auto it = eventRuns_.find(bot.guid);
	if (it == eventRuns_.end()) {
		return;
	}
	auto &run = it->second;
	const std::string why = reason ? reason : "?"; // reason may point into the run
	const auto player = bot.getPlayer();
	if (run.targetId != 0) {
		eventStopAttack(bot, player);
	}
	if (run.leg == Leg::SCRIPT && bot.huntScriptId == run.legScript && run.legScript != 0) {
		bot.huntScriptId = 0;
		s_huntTravelStart.erase(bot.guid);
		bot.state = BotAIState::IDLE;
	}
	if (run.leg == Leg::WALK && bot.hasWalkTarget && bot.walkTarget == run.walkGoal) {
		bot.hasWalkTarget = false;
		clearPlannerWalk(bot.guid);
	}
	const int64_t now = OTSYS_TIME();
	const size_t i = evIdx(run.ev);
	(abort ? s_ev.aborts : s_ev.leaves)[i]++;
	if (run.ev == EventId::WINTERLIGHT && abort && (run.phase == Phase::TRAVEL || run.phase == Phase::APPROACH) && why != "event_over" && why != "off"
	    && why != "hibernate" && why != "command") {
		s_ev.wlApproachFails++; // never reached the island (stuck on the way, displaced, ...)
	}
	noteEnd(why.c_str());
	if (run.ev == EventId::WINTERLIGHT && bot.hibernated && kPerchtSite.region.contains(toPt(bot.currentPos))) {
		// A hibernated bot whose run ends on the island (event off, a drop, an end of window) would stay on an
		// island that is gone after the next boot with no boat back: the twin takes the boat (its position only).
		botlog::debug("[EVENT] winterlight virtual-home bot='{}' guid={} reason={} from=({},{},{}) to=({},{},{})", bot.name, bot.guid, why, bot.currentPos.x,
		                bot.currentPos.y, bot.currentPos.z, kPerchtSite.home.x, kPerchtSite.home.y, kPerchtSite.home.z);
		bot.currentPos = toPos(kPerchtSite.home);
		bot.lastPos = bot.currentPos;
		syncTownIdToPos(bot);
	} else if (run.ev == EventId::WINTERLIGHT && !bot.hibernated && player && kPerchtSite.region.contains(toPt(bot.currentPos))) {
		// The same for an awake bot (`leave now`, exit_stuck, a displaced end on the island): no route
		// leads off the island, so the normal recovery would strand it. Last resort, counted: strandHome=.
		const Position home = toPos(kPerchtSite.home);
		const Position from = bot.currentPos;
		const bool moved = botEngineTeleport("winterlight_home", player, home, false) == RETURNVALUE_NOERROR;
		s_ev.wlStrandHome++;
		botlog::debug("[EVENT] winterlight strand-home bot='{}' guid={} reason={} from=({},{},{}) to=({},{},{}) ok={}", bot.name, bot.guid, why, from.x, from.y,
		                from.z, home.x, home.y, home.z, moved ? 1 : 0);
		if (moved) {
			g_game().addMagicEffect(home, CONST_ME_TELEPORT);
			bot.currentPos = player->getPosition();
			bot.lastPos = bot.currentPos;
			bot.hasWalkTarget = false;
			clearPlannerWalk(bot.guid);
			syncTownIdToPos(bot);
		}
	}
	if (run.ev == EventId::FURY_GATES && why != "death" && kFuryDungeon.contains(toPt(bot.currentPos))) {
		// crystal #88: the dungeon's only way out is the archway; the normal recovery has no route to it (the scale
		// wave's aborted bots climbed the stairs and fell through the hole for the rest of the hour, NAV_WEDGED).
		// Where the archway would have put it: the gate city's exitPosition. Hibernated: the position only.
		const Position home = toPos(run.site < 10 ? kFury[run.site].site.home : kFury[8].site.home);
		const Position from = bot.currentPos;
		if (bot.hibernated || !player) {
			bot.currentPos = home;
			bot.lastPos = home;
			syncTownIdToPos(bot);
			botlog::debug("[EVENT] fury virtual-home bot='{}' guid={} reason={} from=({},{},{}) to=({},{},{})", bot.name, bot.guid, why, from.x, from.y,
			                from.z, home.x, home.y, home.z);
		} else {
			const bool moved = botEngineTeleport("fury_home", player, home, false) == RETURNVALUE_NOERROR;
			s_guards.furyStrandHome++;
			botlog::debug("[EVENT] fury strand-home bot='{}' guid={} reason={} from=({},{},{}) to=({},{},{}) ok={} total={}", bot.name, bot.guid, why,
			                from.x, from.y, from.z, home.x, home.y, home.z, moved ? 1 : 0, s_guards.furyStrandHome);
			if (moved) {
				g_game().addMagicEffect(home, CONST_ME_TELEPORT);
				bot.currentPos = player->getPosition();
				bot.lastPos = bot.currentPos;
				bot.hasWalkTarget = false;
				clearPlannerWalk(bot.guid);
				if (bot.fcState != FloorChangeState::NONE) {
					resetFloorChange(bot);
				}
				syncTownIdToPos(bot);
			}
		}
	}
	if (isOdEvent(run.ev)) {
		eventOdEnd(bot, run, why, abort);
	}
	if (run.ev == EventId::LCS_ROUND) {
		eventLcsEnd(bot, run, why, abort);
	}
	if (isCalEvent(run.ev)) {
		eventCalEnd(bot, run, why, abort);
	}
	if (abort && (why == "stuck" || why == "exit_stuck")) {
		// crystal #75: this site is not picked again for this bot for a while (startEventRun).
		auto &bans = s_guards.bans[bot.guid];
		std::erase_if(bans, [&](const EventGuards::Ban &b) { return b.untilMs <= now || (b.ev == run.ev && b.site == run.site); });
		bans.push_back({ run.ev, run.site, now + STUCK_SITE_COOLDOWN_MS });
		s_guards.stuckBans++;
	}
	botlog::debug("[EVENT] {} bot='{}' guid={} ev={} reason={} phase={} sec={} bites={} kills={} looted={} delivered={} virt={} at=({},{},{}) -> reroll",
	                abort ? "abort" : "end", bot.name, bot.guid, botevent::eventName(run.ev), why, botevent::phaseName(run.phase),
	                (now - run.joinedMs) / 1000, run.bites, run.kills, run.looted, run.delivered, run.virt ? 1 : 0, bot.currentPos.x,
	                bot.currentPos.y, bot.currentPos.z);
	castLog(bot, fmt::format("EVENT: {} {} ({})", abort ? "gave up on" : "done with", botevent::eventName(run.ev), why));
	if (run.ev == EventId::CAKE && run.stage == 3) {
		const auto e = errandRead(bot.guid, player, 0);
		botlog::debug("[EVENT] mark end bot='{}' guid={} reason={} steps={} visited={}({}) armed={} item={} cupcake={} site='{}' sec={}", bot.name, bot.guid, why,
		                run.markSteps, botevent::cake::markVisitedCount(e.visited), markVisitedStr(e.visited), e.armed ? 1 : 0, e.item ? 1 : 0,
		                e.cupcake ? 1 : 0, markSiteName(run.site), (now - run.joinedMs) / 1000);
	}
	if (run.ev == EventId::GRYNCH) {
		// #59: engaged% (live arrivals in a raided city whose run made a kill) is counted at the first kill.
		botlog::debug("[EVENT] grynch end bot='{}' guid={} reason={} city='{}' kills={} giveups={} skipped={} arrivedLive={} sec={}", bot.name, bot.guid, why,
		                kGrynch[std::min<size_t>(run.site, GY_CITIES - 1)].name, run.kills, run.gyGiveups, run.gySkip.size(), run.gyArrivedLive ? 1 : 0,
		                (now - run.joinedMs) / 1000);
	}
	if (run.ev == EventId::SANTA) {
		botlog::debug("[EVENT] santa end bot='{}' guid={} reason={} santa='{}' claimed={} talks={} sec={}", bot.name, bot.guid, why,
		                kSantaCity[std::min<size_t>(run.site, SANTA_N - 1)].city, santaClaimRead(bot.guid, player, 0) ? 1 : 0, run.santaTalkTries,
		                (now - run.joinedMs) / 1000);
	}
	if (run.ev == EventId::LIGHTBEARER) {
		const auto &lp = lbPlayerRead(bot.guid, player, 0);
		botlog::debug("[EVENT] lb end bot='{}' guid={} reason={} litRun={} lit={}/10 ({}) skip={} torch={} site='{}' sec={}", bot.name, bot.guid, why, run.lbLit,
		                botevent::lightbearer::bits(lp.s.litMask), lbMaskStr(lp.s.litMask), lbMaskStr(run.lbSkip), lp.s.hasTorch ? 1 : 0,
		                kLbSite[std::min<uint8_t>(run.site, LB_SITES - 1)].site.name, (now - run.joinedMs) / 1000);
	}
	if (const auto lit = s_cakeLure.runs.find(bot.guid); lit != s_cakeLure.runs.end()) {
		if (lit->second.phase != CakeLurePhase::NONE) {
			eventLureEnd(bot, run, false, "run_end");
		}
		s_cakeLure.runs.erase(bot.guid);
	}
	if (run.ev == EventId::CAKE && run.stage == 2 && player) {
		cakeBiteRead(bot.guid, player); // the #3 join gate reads this while the bot is hibernated
	}
	if (run.ev == EventId::LULLABY_INFANT && !abort) {
		eventCalLullabyNext(bot, player, why); // the infant's next step: a continuation run (s_cal.dlContinue)
	}
	eventRuns_.erase(it);
	s_ev.cakeChase.erase(bot.guid);
	s_ev.cakeSkip.erase(bot.guid);
	bot.consecutivePOIFails = 0; // the run's walk give-ups do not count against the next POI pick
	if (bot.state == BotAIState::IDLE || bot.state == BotAIState::DWELLING) {
		bot.state = BotAIState::IDLE;
		bot.dwellUntil = 0;
		bot.nextRerollTime = now + uniform_random(3, 10) * 1000LL;
	}
}

void BotEngine::dropEventRun(uint32_t guid, const char* reason) {
	const auto it = guidToIndex_.find(guid);
	if (it != guidToIndex_.end()) {
		endEventRun(bots_[it->second], reason, true);
	} else {
		eventRuns_.erase(guid);
	}
}

// =============================================================================================
// Live tick (processBot, before the state switch)
// =============================================================================================

bool BotEngine::tickEventRun(BotState &bot, const std::shared_ptr<Player> &player) {
	auto it = eventRuns_.find(bot.guid);
	if (it == eventRuns_.end() && !s_cal.dlContinue.empty()) {
		// (eventCalLullabyNext): the bot's next Lullaby run, once due, from an idle moment (never mid-hunt)
		if (const auto ct = s_cal.dlContinue.find(bot.guid); ct != s_cal.dlContinue.end() && OTSYS_TIME() >= ct->second) {
			const bool idle = bot.state == BotAIState::IDLE || bot.state == BotAIState::DWELLING;
			if (!player || bot.hibernated || OTSYS_TIME() - ct->second > DL_CONTINUE_MAX_WAIT_MS) {
				s_cal.dlContinue.erase(ct);
				calCnt(EventId::LULLABY_INFANT, "continueDropped")++;
			} else if (idle) {
				s_cal.dlContinue.erase(ct);
				const bool ok = startEventRun(bot, EventId::LULLABY_INFANT, "continue", false);
				calCnt(EventId::LULLABY_INFANT, ok ? "continued" : "continueFail")++;
				it = eventRuns_.find(bot.guid);
			}
		}
	}
	if (it == eventRuns_.end()) {
		// crystal #88 (fix re-run, mwc arm): a bot with no run can still end up in the Fury Dungeon: its town
		// route crossed the gate tile, which takes anyone (fury_gates.lua). It then dwelt on the landing, its
		// town walks wedged (NAV_WEDGED; the archway is not in the portal graph). Put it out where the archway
		// would have: the gate city's exit, as endEventRun does for a run that ends inside.
		if (player && !bot.hibernated && (kFuryLandingRoom.contains(toPt(bot.currentPos)) || kFuryCaves.contains(toPt(bot.currentPos)))
		    && player->getHealth() > 0) {
			// Rate limit (fix re-run: one bot was put out 561 times, its route led straight back over the gate): a bot put out
			// in the last 5 min goes to its town's temple instead of the gate city's exit.
			const int64_t nowStray = OTSYS_TIME();
			auto &lastStray = s_furyStrayMs[bot.guid];
			const bool repeat = lastStray != 0 && nowStray - lastStray < FURY_STRAY_REPEAT_MS;
			lastStray = nowStray;
			Position home = toPos(s_ev.furyGate >= 0 && s_ev.furyGate < 10 ? kFury[s_ev.furyGate].site.home : kFury[8].site.home);
			if (repeat) {
				if (const auto town = g_game().map.towns.getTown(bot.townId)) {
					home = town->getTemplePosition();
				}
				s_guards.furyStrayRepeat++;
			}
			const Position from = bot.currentPos;
			const bool moved = botEngineTeleport("fury_stray", player, home, false) == RETURNVALUE_NOERROR;
			s_guards.furyStray++;
			botlog::debug("[EVENT] fury stray-out bot='{}' guid={} state={} from=({},{},{}) to=({},{},{}) {} ok={} total={} repeats={}", bot.name, bot.guid,
			                static_cast<int>(bot.state), from.x, from.y, from.z, home.x, home.y, home.z, repeat ? "temple" : "gate_exit", moved ? 1 : 0,
			                s_guards.furyStray, s_guards.furyStrayRepeat);
			if (moved) {
				g_game().addMagicEffect(home, CONST_ME_TELEPORT);
				bot.currentPos = player->getPosition();
				bot.lastPos = bot.currentPos;
				bot.hasWalkTarget = false;
				clearPlannerWalk(bot.guid);
				if (bot.fcState != FloorChangeState::NONE) {
					resetFloorChange(bot);
				}
				syncTownIdToPos(bot);
			}
		}
		return false;
	}
	auto &run = it->second;
	if (run.virt) {
		run.virt = false;
		// A trip the virtual sim was carrying goes on awake (the wake keeps TRAVELING / the leg's
		// HUNTING state): keep the leg so it is not started a second time. Debug run 4: a bot woken
		// mid-boat-trip re-issued startTravel, which refused, and the run aborted as stuck.
		if (bot.state == BotAIState::TRAVELING || bot.travelDestTownId != 0) {
			run.leg = Leg::TOWN;
		} else if (run.legScript != 0 && bot.huntScriptId == run.legScript) {
			run.leg = Leg::SCRIPT;
		} else {
			run.leg = Leg::STUCK;
		}
		run.virtArriveMs = 0;
		botlog::debug("[EVENT] wake bot='{}' guid={} ev={} phase={} at=({},{},{})", bot.name, bot.guid, botevent::eventName(run.ev),
		                botevent::phaseName(run.phase), bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
	}
	// A fight (doSelfDefense / idle defense) owns the bot until it is over; the run resumes after,
	// from wherever the bot stands (COMBAT exits to IDLE and the roll is held by isEventRunning).
	// v4 (#31): a lure on the hook that is not ticked this time: note why (`lure lostwhy` untick=).
	const auto lureUntick = [&](const char* why) {
		if (const auto lit = s_cakeLure.runs.find(bot.guid); lit != s_cakeLure.runs.end() && lit->second.phase != CakeLurePhase::NONE) {
			lit->second.untickWhy = why;
			lit->second.untickMs = OTSYS_TIME();
		}
	};
	if (bot.state == BotAIState::COMBAT || bot.state == BotAIState::FLEEING || bot.state == BotAIState::PK_ATTACK) {
		lureUntick(bot.state == BotAIState::COMBAT ? "combat" : (bot.state == BotAIState::FLEEING ? "fleeing" : "pk_attack"));
		return false;
	}
	const auto* site = eventSite(run);
	if (!site) {
		endEventRun(bot, "no_site", true);
		return false;
	}
	// A run on its way for a stage the event has left (stage 2 -> 3: the eaters' trip is over) ends too, and
	// so does one on its way to a city whose Grynch raid is over (#59).
	if (run.phase == Phase::TRAVEL || run.phase == Phase::APPROACH) {
		if (!eventRunActive(run)) {
			endEventRun(bot, "event_over", true);
			return false;
		}
	}
	// #59: a Grynch raider on a walk leg (to a goblin seen on the scan, or back to the city centre) that has a
	// goblin in view on its floor, or whose goblin is dead or 8+ tiles off the walk's goal, stops the walk and
	// decides again. Checked once a second.
	if (run.ev == EventId::GRYNCH && run.phase == Phase::PERFORM && run.leg == Leg::WALK && player && OTSYS_TIME() >= run.gyCutMs) {
		const int64_t nowCut = OTSYS_TIME();
		run.gyCutMs = nowCut + 1000;
		const char* why = nullptr;
		for (const auto &m : Spectators().find<Monster>(bot.currentPos, false, 7, 7, 5, 5)) {
			if (isGoblin(m) && m->getPosition().z == bot.currentPos.z && std::find(run.gySkip.begin(), run.gySkip.end(), m->getID()) == run.gySkip.end()) {
				why = "goblin_in_view";
				break;
			}
		}
		if (!why && run.gyGoalId != 0 && nowCut - run.legStartMs > 15000) {
			const auto gob = g_game().getCreatureByID(run.gyGoalId);
			if (!isGoblin(gob)) {
				why = "goal_gone";
			} else if (gob->getPosition().z != run.walkGoal.z || evCheb(gob->getPosition(), run.walkGoal) >= 8) {
				why = "goal_moved";
			}
		}
		if (why) {
			bot.hasWalkTarget = false;
			clearPlannerWalk(bot.guid);
			run.leg = Leg::STUCK;
			if (!player->listWalkDir.empty()) {
				player->listWalkDir.clear();
				player->stopEventWalk();
			}
			run.nextWalkMs = 0;
			run.nextActMs = 0;
			s_xmas.legCuts++;
			botlog::debug("[EVENT] grynch legcut bot='{}' guid={} why={} walkSec={} at=({},{},{})", bot.name, bot.guid, why, (nowCut - run.legStartMs) / 1000, bot.currentPos.x,
			                bot.currentPos.y, bot.currentPos.z);
		}
	}
	// v4 (#31): a lure on the hook is never left to a walk leg (a patrol walk started before the
	// golem turned to this bot): cut the leg, the lure drives the bot this tick.
	if (run.leg == Leg::WALK) {
		if (const auto lit = s_cakeLure.runs.find(bot.guid); lit != s_cakeLure.runs.end() && lit->second.phase != CakeLurePhase::NONE) {
			bot.hasWalkTarget = false;
			clearPlannerWalk(bot.guid);
			run.leg = Leg::STUCK;
			if (player && !player->listWalkDir.empty()) { // v4 (#31): stop the autowalk where it stands (bot_combat's pattern)
				player->listWalkDir.clear();
				player->stopEventWalk();
			}
			s_cakeLure.city[std::min<uint8_t>(run.site, 4)].legCuts++;
			botlog::debug("[EVENT] lure legcut bot='{}' guid={} golem={} phase={}", bot.name, bot.guid, lit->second.golemId, cakeLurePhaseName(lit->second.phase));
		}
	}
	// The TOWN leg's PZ walk-off (eventStartLeg): doIdle drives that walk while the lock lasts; once it is gone
	// (or the hold is over) the leg below starts the journey.
	if (run.pzWaitMs > 0 && bot.hasWalkTarget && player && player->isPzLocked() && OTSYS_TIME() - run.pzWaitFirstMs < PZ_WAIT_MAX_MS) {
		return false;
	}
	if (eventLegInFlight(bot, run)) {
		lureUntick(run.leg == Leg::WALK ? "leg_walk" : (run.leg == Leg::TOWN ? "leg_town" : "leg_script"));
		return false; // travel / the authored leg / the walk drive the bot this tick
	}
	switch (run.phase) {
		case Phase::TRAVEL:
		case Phase::APPROACH: {
			// #30: a machine run that starts on Cake Keep Isle takes the way off it first (walk-out,
			// then leg 2157 with the Pemaret ride), as the stage-2 leave does.
			if (run.ev == EventId::CAKE && run.stage == 3 && run.site < MARK_SITE_ISLE && kCakeIsle.region.contains(toPt(bot.currentPos))) {
				if (eventMarkExitIsle(bot, run)) {
					return true;
				}
				endEventRun(bot, "stuck", true);
				return false;
			}
			// crystal #88: inside the Fury Dungeon on the landing floor (z13) the way to the z14 stand is the hole,
			// taken as a step; never a cross-floor planner walk (it stalled 4-5 tiles short of the hole, 3 of 36 runs).
			if (run.ev == EventId::FURY_GATES && site->region.contains(toPt(bot.currentPos)) && bot.currentPos.z == kFuryHole.z
			    && site->stand.z == kFuryStairs.z && eventFuryFloorStep(bot, run, true)) {
				return true;
			}
			const Leg leg = botevent::nextLeg(*site, bot.townId, toPt(bot.currentPos), run.tries);
			if (leg == Leg::ARRIVED) {
				eventArrive(bot, run);
				return true;
			}
			if (leg == Leg::STUCK) {
				endEventRun(bot, "stuck", true);
				return false;
			}
			eventStartLeg(bot, run, leg, *site, false);
			return true;
		}
		case Phase::PERFORM:
			return eventPerform(bot, run, player);
		case Phase::LEAVE:
			return eventLeaveStep(bot, run);
	}
	return false;
}

// =============================================================================================
// Hibernated twin
// =============================================================================================

void BotEngine::hibernateEventRun(BotState &bot) {
	auto it = eventRuns_.find(bot.guid);
	if (it == eventRuns_.end()) {
		return;
	}
	auto &run = it->second;
	if (run.ev == EventId::CAKE && run.stage == 3) {
		// #30: the errand is the player's own (KV, the core's step-in scripts): a hibernated bot does
		// not walk it, so the run ends here. What the bot did stays done; an awake reroll may go on.
		endEventRun(bot, "hibernate", false);
		return;
	}
	if (isOdAwakeOnly(run.ev) || run.ev == EventId::LCS_ROUND || isCalAwakeOnly(run.ev)) {
		// #85 / #68: the grinders, the food and the chest are the player's own (KV, the core's Actions).
		endEventRun(bot, "hibernate", false);
		return;
	}
	if (run.ev == EventId::LIGHTBEARER || run.ev == EventId::SANTA) {
		// #52: the torch use is the player's own (the core's Action): a hibernated bot lights nothing.
		// #59: the same for Santa's present (his dialog, the core's claim): no virtual presents.
		endEventRun(bot, "hibernate", false);
		return;
	}
	if (run.leg == Leg::SCRIPT && bot.huntScriptId == run.legScript && run.legScript != 0) {
		// The authored leg is a live walk; the twin covers the rest of the trip on a timer.
		bot.huntScriptId = 0;
		s_huntTravelStart.erase(bot.guid);
		bot.state = BotAIState::DWELLING;
	}
	if (run.targetId != 0) {
		eventStopAttack(bot, bot.getPlayer());
		run.targetId = 0;
	}
	// A hibernated bot changes no world state: no lure (the golem stays where it is), role chosen again on wake.
	if (const auto lit = s_cakeLure.runs.find(bot.guid); lit != s_cakeLure.runs.end()) {
		if (lit->second.phase != CakeLurePhase::NONE) {
			eventLureEnd(bot, run, false, "hibernate");
		}
		if (!lit->second.roleForced) {
			lit->second.roleSet = false; // a test-forced role (`event role`) survives the hibernation
		}
	}
	if (bot.state != BotAIState::TRAVELING) {
		bot.state = BotAIState::DWELLING;
		bot.dwellUntil = OTSYS_TIME() + 3600000;
	}
	run.leg = bot.state == BotAIState::TRAVELING ? Leg::TOWN : Leg::STUCK;
	run.virt = true;
	run.virtArriveMs = 0;
	botlog::debug("[EVENT] hibernate bot='{}' guid={} ev={} phase={} at=({},{},{})", bot.name, bot.guid, botevent::eventName(run.ev),
	                botevent::phaseName(run.phase), bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
}

bool BotEngine::virtualTickEventRun(BotState &bot) {
	auto it = eventRuns_.find(bot.guid);
	if (it == eventRuns_.end()) {
		return false;
	}
	auto &run = it->second;
	if (run.ev == EventId::CAKE && run.stage == 3) {
		endEventRun(bot, "hibernate", false); // #30: never carried by the twin (hibernateEventRun)
		return false;
	}
	if (run.ev == EventId::LIGHTBEARER || run.ev == EventId::SANTA || isOdAwakeOnly(run.ev) || run.ev == EventId::LCS_ROUND || isCalAwakeOnly(run.ev)) {
		endEventRun(bot, "hibernate", false); // never carried by the twin (hibernateEventRun)
		return false;
	}
	run.virt = true;
	if (run.leg == Leg::TOWN && (bot.travelDestTownId != 0 || bot.state == BotAIState::TRAVELING)) {
		return false; // the virtual travel sim carries the boat/carpet trip
	}
	if (run.leg == Leg::TOWN) {
		run.leg = Leg::STUCK;
	}
	const auto* site = eventSite(run);
	if (!site) {
		endEventRun(bot, "no_site", true);
		return false;
	}
	const int64_t now = OTSYS_TIME();
	switch (run.phase) {
		case Phase::TRAVEL:
		case Phase::APPROACH: {
			if (!eventRunActive(run)) {
				endEventRun(bot, "event_over", true);
				return false;
			}
			if (run.virtArriveMs == 0) {
				const Leg leg = botevent::nextLeg(*site, bot.townId, toPt(bot.currentPos), run.tries);
				if (leg == Leg::TOWN) {
					if (!eventStartLeg(bot, run, Leg::TOWN, *site, false) && run.tries.town >= botevent::MAX_TOWN_TRIES) {
						endEventRun(bot, "stuck", true);
						return false;
					}
					return bot.state != BotAIState::TRAVELING;
				}
				if (leg == Leg::STUCK) {
					endEventRun(bot, "stuck", true);
					return false;
				}
				// A site behind a walk-on gate (Fury Gates): the walk to the gate plus the dungeon's own ~30
				// tiles, not the straight line across the map to the dungeon.
				const int32_t tiles = (site->gate.x != 0 && !site->region.contains(toPt(bot.currentPos)))
					? evCheb(bot.currentPos, toPos(site->gate)) + 30
					: evCheb(bot.currentPos, toPos(site->stand));
				run.virtArriveMs = now + botevent::virtualEtaMs(tiles, leg == Leg::SCRIPT && site->gate.x == 0 ? 1 : 0);
				run.phase = Phase::APPROACH;
				bot.state = BotAIState::DWELLING;
				bot.dwellUntil = run.virtArriveMs + 3600000;
			} else if (now >= run.virtArriveMs) {
				bot.currentPos = toPos(site->stand);
				bot.lastPos = bot.currentPos;
				eventArrive(bot, run);
				bot.state = BotAIState::DWELLING;
				bot.dwellUntil = run.performUntilMs + 3600000;
			}
			return true;
		}
		case Phase::PERFORM: {
			const bool active = eventPerformActive(bot, run); // #31 stay-until-done; #59: the Grynch twin leaves when its city's raid is over
			// Stage 1: a city left without golems is left for one that has some (the virtual trip is a timer).
			if (active && run.ev == EventId::CAKE && run.stage == 1 && s_ev.golems[std::min<uint8_t>(run.site, 4)] == 0
			    && eventSwitchCity(bot, run, "city_empty")) {
				return true;
			}
			if (now >= run.performUntilMs || !active) {
				const char* why = active ? "perform_time" : (run.ev == EventId::GRYNCH ? "wave_cleared" : "event_over");
				run.phase = Phase::LEAVE;
				run.lastAct = why;
				run.virtArriveMs = 0;
				botlog::debug("[EVENT] leave bot='{}' guid={} ev={} reason={} stayed={}s virtual=1", bot.name, bot.guid, botevent::eventName(run.ev),
				                why, (now - run.arrivedMs) / 1000);
			}
			return true;
		}
		case Phase::LEAVE: {
			if (run.virtArriveMs == 0) {
				const int32_t tiles = site->gate.x != 0 ? 30 : (site->home.x != 0 ? evCheb(bot.currentPos, toPos(site->home)) : 0); // the archway lands at home
				run.virtArriveMs = now + (site->home.x != 0 ? botevent::virtualEtaMs(tiles, site->backScriptId ? 1 : 0) : 0);
			} else if (now >= run.virtArriveMs) {
				if (site->home.x != 0) {
					bot.currentPos = toPos(site->home);
					bot.lastPos = bot.currentPos;
				}
				bot.state = BotAIState::IDLE;
				endEventRun(bot, run.lastAct.empty() ? "left" : run.lastAct.c_str(), false);
				return false;
			}
			return true;
		}
	}
	return false;
}

// =============================================================================================
// Admin surface
// =============================================================================================

std::string BotEngine::eventCommand(const std::string &argIn) {
	const std::string arg = lower(argIn);
	const int64_t now = OTSYS_TIME();
	std::istringstream ss(arg);
	std::string sub, a1, a2, a3, a4;
	ss >> sub >> a1 >> a2 >> a3 >> a4;
	if (sub.empty() || sub == "status") {
		const bool enabled = s_ev.enabledOverride >= 0 ? s_ev.enabledOverride == 1 : g_configManager().getBoolean(BOT_EVENT_ENABLE);
		std::string out = fmt::format("[EVENT] enabled={} (override={}) joinChance={}% maxBots={} perform={}-{}s retreatHp={}%\n", enabled ? 1 : 0,
		                              s_ev.enabledOverride, g_configManager().getNumber(BOT_EVENT_JOIN_CHANCE_PCT),
		                              g_configManager().getNumber(BOT_EVENT_MAX_BOTS), g_configManager().getNumber(BOT_EVENT_PERFORM_MIN_SEC),
		                              g_configManager().getNumber(BOT_EVENT_PERFORM_MAX_SEC), g_configManager().getNumber(BOT_EVENT_RETREAT_HP_PCT));
		for (const auto &spec : botevent::eventTable()) {
			int32_t stage = 0;
			const bool active = eventActive(spec.id, &stage);
			const size_t i = evIdx(spec.id);
			std::array<uint32_t, 4> ph {};
			uint32_t virt = 0, total = 0;
			for (const auto &[g, r] : eventRuns_) {
				if (r.ev == spec.id) {
					total++;
					ph[static_cast<size_t>(r.phase)]++;
					virt += r.virt ? 1 : 0;
				}
			}
			out += fmt::format("  {} ({}): active={} stage={} forced={}s runs={} travel={} approach={} perform={} leave={} virt={} join={} arrive={} end={} abort={}\n",
			                   botevent::eventName(spec.id), spec.title, active ? 1 : 0, stage,
			                   s_ev.forcedUntil[i] > now ? (s_ev.forcedUntil[i] - now) / 1000 : 0, total, ph[0], ph[1], ph[2], ph[3], virt,
			                   s_ev.joins[i], s_ev.arrives[i], s_ev.leaves[i], s_ev.aborts[i]);
		}
		out += eventOdStatus();
		out += eventLcsStatus();
		out += eventCalStatus();
		out += fmt::format("  cake world: kv={} stage={} layer={} progress={} window={} golemsLured={} substances={} golemsLive={},{},{},{},{} edible={}\n",
		                   s_ev.cakeKvPresent ? 1 : 0, s_ev.cakeStage, s_ev.cakeLayer, s_ev.cakeProgress, s_ev.cakeWindow ? 1 : 0, s_ev.golemsLured,
		                   s_ev.substances, s_ev.golems[0], s_ev.golems[1], s_ev.golems[2], s_ev.golems[3], s_ev.golems[4], s_ev.cakeEdible.size());
		{
			const auto &cv = s_ev.verdicts[evIdx(EventId::CAKE)];
			out += fmt::format("  cake join verdicts: yes={} level={} premium={} voc={} cap={} roll={} full={} (full={} cooldown={}) biteCache={}\n", cv[0], cv[3], cv[4],
			                   cv[5], cv[6], cv[7], cv[8], s_ev.fullFull, s_ev.fullCooldown, s_ev.biteCache.size());
		}
		out += fmt::format("  cake phase: {} for {}s\n", botevent::cake::stage1PhaseName(s_cakeLure.phase),
		                   s_cakeLure.phaseSinceMs ? (now - s_cakeLure.phaseSinceMs) / 1000 : 0);
		out += fmt::format("  cake lure: share={}% held={} claims={} switches={} roles->lure={} ->kill={} ambientSpared={}\n", s_cakeLure.sharePct, s_cakeLure.held,
		                   s_cakeLure.claim.size(), s_cakeLure.switches, s_cakeLure.rolesToLure, s_cakeLure.rolesToKill, s_ev.spared);
		for (size_t c = 0; c < 5; ++c) {
			const auto &cl = s_cakeLure.city[c];
			std::string fails;
			for (const auto &[k, v] : cl.fails) {
				fails += fmt::format(" {}={}", k, v);
			}
			const bool ka = botevent::cake::killAllowed(s_ev.golems[c], cl.spawned, cl.luredSince, s_cakeLure.sharePct, cl.lurers);
			std::string lostTo;
			for (const auto &[k, v] : cl.lostTo) {
				lostTo += fmt::format(" {}={}", k, v);
			}
			std::string lostWhy;
			for (const auto &[k, v] : cl.lostWhy) {
				lostWhy += fmt::format(" {}={}", k, v);
			}
			const std::string v3line = fmt::format("      v3: pass={} escape={} boxed={} push={} narrow={} clear={} handoff={} yieldRefused={} pickSkipCloser={} killed={} extractedFar={} lostTo=({})\n"
			                                       "      v4: lostWhy=({}) legCuts={} leashStops={} handoffRefused={}\n", cl.passes, cl.escapes, cl.boxed, cl.pushes, cl.narrow, cl.clears,
			                   cl.handoffs, cl.yieldRefused, cl.pickSkipCloser, cl.killed, cl.extractedFar, lostTo.empty() ? std::string() : lostTo.substr(1),
			                   lostWhy.empty() ? std::string() : lostWhy.substr(1), cl.legCuts, cl.leashStops, cl.handoffRefused);
			out += fmt::format("    {}: live={} spawned={} luredSince={} killAllowed={} bots={} lurers={} cap={} incoming={} busy={} lureStart={} aggro={} (block={}/{}) success={} fail={}{} switchedOut={} capMove={} capLeave={} capToKill={} machine={}{}\n",
			                   kRaid[c].site.name, s_ev.golems[c], cl.spawned, cl.luredSince, ka ? 1 : 0, cl.bots, cl.lurers, botevent::cake::lurerCap(s_ev.golems[c]),
			                   cl.incoming, cl.busy, cl.starts, cl.aggro, cl.blockAggro, cl.blockTries, cl.success, cl.failed,
			                   fails.empty() ? std::string() : " (" + fails.substr(1) + ")", cl.switchesOut, cl.capMoves, cl.capLeaves, cl.capToKill,
			                   cl.machine.empty() ? std::string("unchecked") : fmt::format("({},{},{})", cl.machine.front().x, cl.machine.front().y, cl.machine.front().z),
			                   cl.machineChecked ? (cl.machineFound ? " verified" : " NOT-FOUND") : "");
			out += v3line;
		}
		{
			uint64_t fails = 0;
			std::string fs;
			for (const auto &[k, n] : s_ev.markFails) {
				fails += n;
				fs += fmt::format(" {}={}", k, n);
			}
			const uint64_t steps = s_ev.markIsle + s_ev.markMachine;
			out += fmt::format("  cake mark (stage 3): brutusKv={} brutus={} pos=({},{},{}) base={} runId={} endCleaned={} steps={} isle={} machine={} byCity={},{},{},{},{} stepOk={}% helps={} items={} cupcakes={} done={} gos={} fails={}{} join done={} awaitBrutus={} asleep={} reads={}\n",
			                   s_ev.cakeBrutusActive ? 1 : 0, s_ev.brutusId, s_ev.brutusPos.x, s_ev.brutusPos.y, s_ev.brutusPos.z, s_ev.cakeBase.size(), s_ev.cakeRunId,
			                   s_ev.cakeEndCleaned ? 1 : 0, steps, s_ev.markIsle, s_ev.markMachine, s_ev.markCity[0], s_ev.markCity[1], s_ev.markCity[2], s_ev.markCity[3],
			                   s_ev.markCity[4], (steps + fails) ? steps * 100 / (steps + fails) : 100, s_ev.markHelps, s_ev.markItems, s_ev.markCupcakes, s_ev.markDone,
			                   s_ev.markGos, fails, fs.empty() ? std::string() : " (" + fs.substr(1) + ")", s_ev.markJoinDone, s_ev.markJoinBrutus, s_ev.markJoinAsleep,
			                   s_ev.markReads);
		}
		out += fmt::format("  halloween world: pumpkin={} hp={}% pos=({},{},{}) kills={}\n", s_ev.pumpkinId, s_ev.pumpkinHpPct, s_ev.pumpkinPos.x,
		                   s_ev.pumpkinPos.y, s_ev.pumpkinPos.z, s_ev.pumpkinKills);
		{
			const auto &mv = s_ev.verdicts[evIdx(EventId::FULL_MOON)];
			out += fmt::format("  full_moon world: seasonalKv={} calendarActive={} endTs={} weresLive={} wereKills={} verdicts yes={} level={} premium={} cap={} roll={}\n",
			                   s_ev.moonKvFound ? 1 : 0, s_ev.moonKvActive ? 1 : 0, s_ev.moonEndTs, s_ev.weresLive, s_ev.wereKills, mv[0], mv[3], mv[4], mv[6], mv[7]);
		}
		{
			const auto &sv = s_ev.verdicts[evIdx(EventId::STAMPEDE)];
			out += fmt::format("  stampede world: seasonalKv={} calendarActive={} endTs={} elephantsLive={} seen={} elephantKills={} verdicts yes={} level={} premium={} cap={} roll={}\n",
			                   s_ev.stampKvFound ? 1 : 0, s_ev.stampKvActive ? 1 : 0, s_ev.stampEndTs, s_ev.elephantsLive, s_ev.stampSeen ? 1 : 0,
			                   s_ev.elephantKills, sv[0], sv[3], sv[4], sv[6], sv[7]);
			const auto &fv = s_ev.verdicts[evIdx(EventId::FURY_GATES)];
			out += fmt::format("  fury_gates world: seasonalKv={} calendarActive={} endTs={} gate={} city='{}' dungeonLive={} furyKills={} gateSteps={} "
			                   "gateBounces={} exitSteps={} verdicts yes={} level={} premium={} voc/promoted={} cap={} roll={}\n",
			                   s_ev.furyKvFound ? 1 : 0, s_ev.furyKvActive ? 1 : 0, s_ev.furyEndTs, s_ev.furyGate, s_ev.furyGate >= 0 ? kFury[s_ev.furyGate].city : "-",
			                   s_ev.furyLive, s_ev.furyKills, s_ev.gateSteps, s_ev.gateBounces, s_ev.exitSteps, fv[0], fv[3], fv[4], fv[5], fv[6], fv[7]);
		}
		out += fmt::format("  lightbearer world: {}\n  lightbearer loop: {}\n", lbWorldStr(static_cast<int64_t>(std::time(nullptr))), lbClosedLoopStr());
		{
			const auto &gv = s_ev.verdicts[evIdx(EventId::GRYNCH)];
			const auto &sv = s_ev.verdicts[evIdx(EventId::SANTA)];
			out += fmt::format("  grynch world: {}\n  grynch loop: {} verdicts yes={} level={} cap={} roll={}\n  santa loop: {} verdicts yes={} cap={} roll={} full={}\n",
			                   gyWorldStr(now), gyLoopStr(), gv[0], gv[3], gv[6], gv[7], santaLoopStr(), sv[0], sv[6], sv[7], sv[8]);
			const auto &wv = s_ev.verdicts[evIdx(EventId::WINTERLIGHT)];
			out += fmt::format("  winterlight world: seasonalKv={} calendarActive={} endTs={} boat={} boatBack={} islandLive={} verdicts yes={} level={} premium={} cap={} roll={}\n"
			                   "  winterlight loop: {}\n",
			                   s_ev.wlKvFound ? 1 : 0, s_ev.wlKvActive ? 1 : 0, s_ev.wlEndTs, s_ev.wlBoat ? 1 : 0, s_ev.wlBoatBack ? 1 : 0, s_ev.wlLive, wv[0], wv[3],
			                   wv[4], wv[6], wv[7], wlClosedLoopStr());
		}
		out += fmt::format("  totals: bites={} biteMiss={} golemKills={} looted={} delivered={} cakeUnreachable={} turnsSkipped={}\n  end reasons:", s_ev.bites, s_ev.biteMiss,
		                   s_ev.kills, s_ev.looted, s_ev.delivered, s_ev.cakeUnreach, eventTurnsLost());
		for (const auto &[k, v] : s_ev.endReasons) {
			out += fmt::format(" {}={}", k, v);
		}
		return out;
	}
	if (sub == "feasttrace") {
		// TEST HOOK (King Chuck's feast): every kite decision of the feast's bots as a `feast trace` line
		s_od.feastTrace = a1 == "on";
		return fmt::format("feast trace {}", s_od.feastTrace ? "on" : "off");
	}
	if (sub == "on" || sub == "off") {
		s_ev.enabledOverride = sub == "on" ? 1 : 0;
		uint32_t ended = 0;
		if (sub == "off") {
			std::vector<uint32_t> guids;
			for (const auto &[g, r] : eventRuns_) {
				guids.push_back(g);
			}
			for (const uint32_t g : guids) {
				// #58: an awake bot on Percht Island takes the boat home (the LEAVE phase) instead of
				// being dropped where it stands: the planner has no way off the island (camera run:
				// three pinned bots stood on it after `event off`).
				const auto bi = guidToIndex_.find(g);
				auto &r = eventRuns_[g];
				if (bi != guidToIndex_.end() && r.ev == EventId::WINTERLIGHT && !r.virt && !bots_[bi->second].hibernated
				    && kPerchtSite.region.contains(toPt(bots_[bi->second].currentPos))) {
					if (r.phase != Phase::LEAVE) {
						eventStopAttack(bots_[bi->second], bots_[bi->second].getPlayer());
						r.phase = Phase::LEAVE;
						r.lastAct = "off";
						r.leaveTries = {};
						r.virtArriveMs = 0;
						botlog::debug("[EVENT] leave bot='{}' guid={} ev=winterlight reason=off (walks to the island boat)", bots_[bi->second].name, g);
					}
					continue;
				}
				dropEventRun(g, "off");
				ended++;
			}
		}
		botlog::debug("[EVENT] switch {} ended={}", sub, ended);
		return fmt::format("Event strategies {} (runtime, resets on engine load). Runs ended: {}.", sub, ended);
	}
	if (sub == "force") {
		const auto ev = botevent::eventFromName(a1);
		if (ev == EventId::NONE) {
			return "Usage: event force cake|halloween|full_moon|stampede|fury_gates|lightbearer|grynch|santa|winterlight [minutes]";
		}
		const int32_t mins = a2.empty() ? 60 : std::clamp(std::atoi(a2.c_str()), 1, 600);
		s_ev.forcedUntil[evIdx(ev)] = now + mins * 60000LL;
		s_ev.nextRefreshMs = 0;
		botlog::debug("[EVENT] force ev={} minutes={}", botevent::eventName(ev), mins);
		return fmt::format("Bots treat '{}' as active for {} min (the event itself is not started: use the core's own trigger).",
		                   botevent::eventName(ev), mins);
	}
	if (sub == "unforce") {
		s_ev.forcedUntil = {};
		return "Forced events cleared.";
	}
	if (sub == "spawn" && a1 == "pumpkin") {
		// TEST HOOK: the same call halloween.lua's globalevent makes (Game.createMonster(name, pos, false,
		// true)), so the pumpkin can be tested outside Oct 31 - Nov 3 without touching the date logic.
		const auto m = Monster::createMonster("The Mutated Pumpkin");
		if (!m) {
			return "Monster type 'The Mutated Pumpkin' not loaded.";
		}
		const Position pos = kPumpkinSpawns[uniform_random(0, 2)];
		if (!g_game().placeCreature(m, pos, false, true)) {
			return "Could not place the pumpkin.";
		}
		m->onSpawn(pos);
		s_ev.nextRefreshMs = 0;
		s_ev.nextPumpkinScanMs = 0;
		botlog::debug("[EVENT] test-spawn pumpkin id={} pos=({},{},{})", m->getID(), pos.x, pos.y, pos.z);
		return fmt::format("The Mutated Pumpkin spawned at ({},{},{}) id={}.", pos.x, pos.y, pos.z, m->getID());
	}
	if (sub == "spawn" && a1 == "grynch") {
		// TEST HOOK (#59): one wave of christmas.lua's raid in a city (`event spawn grynch <city|index>`), with the
		// call its spawnWave makes: WAVE_SIZE (25) times Game.createMonster("Grynch Clan Goblin", a random tile of
		// the city's box on a random floor of its range, extended=false, force=false); a tile that refuses the
		// goblin stays empty, as in the core. The raid globalevent fires only hourly inside Dec 20 -> 28; no date
		// logic is touched. Run it again 2 and 3 min later for the raid's next waves.
		int32_t ci = -1;
		if (!a2.empty() && std::isdigit(static_cast<unsigned char>(a2[0]))) {
			ci = std::atoi(a2.c_str());
		}
		for (int32_t i = 0; ci < 0 && i < GY_CITIES; ++i) {
			if (!a2.empty() && lower(kGrynch[i].name).rfind(a2, 0) == 0) {
				ci = i;
			}
		}
		if (ci < 0 || ci >= GY_CITIES) {
			return "Usage: event spawn grynch <thais|carlin|ab'dendriel|venore|kazordoon|darashia|ankrahmun|port hope|edron|liberty bay|svargrond|yalahar|rathleton|0..12>";
		}
		const auto &b = kGrynch[ci].box;
		int32_t placed = 0;
		for (int32_t k = 0; k < 25; ++k) {
			const auto m = Monster::createMonster("Grynch Clan Goblin");
			if (!m) {
				return "Monster type 'Grynch Clan Goblin' not loaded.";
			}
			const Position pos(static_cast<uint16_t>(uniform_random(b.x0, b.x1)), static_cast<uint16_t>(uniform_random(b.y0, b.y1)), static_cast<uint8_t>(uniform_random(b.z0, b.z1)));
			if (g_game().placeCreature(m, pos, false, false)) {
				m->onSpawn(pos);
				placed++;
			}
		}
		s_xmas.spawnHook++;
		s_xmas.nextScanMs = 0;
		botlog::debug("[EVENT] test-spawn grynch city='{}' placed={}/25", kGrynch[ci].name, placed);
		return fmt::format("Grynch wave in {}: {}/25 goblins placed (test hook, christmas.lua's spawnWave call).", kGrynch[ci].name, placed);
	}
	if (sub == "lure" && a1 == "map") {
		// ASCII around a city's machine: '#' a golem cannot walk, 'P' protection zone, 'X' extraction
		// tile, 'B' baker, 'g' golem, 'p' player/bot, digit = lure field cost / 10 (last digit), '?' walkable, unreachable.
		int32_t ci = a2.empty() ? 0 : std::atoi(a2.c_str());
		for (size_t i = 0; i < 5; ++i) {
			if (!a2.empty() && lower(kRaid[i].site.name).rfind(a2, 0) == 0) {
				ci = static_cast<int32_t>(i);
			}
		}
		ci = std::clamp(ci, 0, 4);
		const auto &field = lureField(static_cast<size_t>(ci), now);
		const auto &cl = s_cakeLure.city[static_cast<size_t>(ci)];
		Position m = cl.machine.front();
		if (!a3.empty() && !a4.empty()) { // `lure map <city> <x> <y>`: centre elsewhere (e.g. a raid spot)
			m = Position(static_cast<uint16_t>(std::atoi(a3.c_str())), static_cast<uint16_t>(std::atoi(a4.c_str())), 7);
		}
		std::string out = fmt::format("[EVENT] lure map {} centre=({},{},{}) verified={} fieldReachable={}\n", kRaid[ci].site.name, m.x, m.y, m.z,
		                              cl.machineFound ? 1 : 0, cl.fieldTiles);
		for (int32_t dy = -10; dy <= 10; ++dy) {
			out += fmt::format("{:5} ", m.y + dy);
			for (int32_t dx = -16; dx <= 16; ++dx) {
				const Position p(static_cast<uint16_t>(m.x + dx), static_cast<uint16_t>(m.y + dy), m.z);
				const auto tile = g_game().map.getTile(p);
				char ch = '#';
				if (std::find(cl.machine.begin(), cl.machine.end(), p) != cl.machine.end()) {
					ch = 'X';
				} else if (p == kRaid[ci].baker) {
					ch = 'B';
				} else if (tile && tile->hasFlag(TILESTATE_PROTECTIONZONE)) {
					ch = 'P';
				} else if (golemWalkStatic(p)) {
					const uint16_t v = field.at(toPt(p));
					ch = v == botevent::cake::FIELD_INF ? '?' : static_cast<char>('0' + (v / 10) % 10);
				}
				if (const auto c = tile ? tile->getTopCreature() : nullptr) {
					ch = c->getMonster() ? 'g' : (c->getPlayer() ? 'p' : (c->getNpc() ? 'B' : ch));
				}
				out += ch;
			}
			out += '\n';
		}
		return out;
	}
	if (sub == "cake" && a1 == "clear") {
		// TEST HOOK (#30): removes the edible ground floor of the cake tower, i.e. the world state the
		// players leave when the last round is eaten (eating_window.lua's final round, the cake base
		// shows). Only for testing stage 3 without 87 players biting; no core state is written.
		uint32_t removed = 0;
		for (int32_t x = kCakeTower.x0; x <= kCakeTower.x1; ++x) {
			for (int32_t y = kCakeTower.y0; y <= kCakeTower.y1; ++y) {
				const Position p(static_cast<uint16_t>(x), static_cast<uint16_t>(y), 7);
				for (int32_t k = 0; k < 4; ++k) {
					const auto item = edibleItemAt(p);
					if (!item || item == g_game().map.getTile(p)->getGround()) {
						break;
					}
					if (g_game().internalRemoveItem(item) != RETURNVALUE_NOERROR) {
						break;
					}
					removed++;
				}
			}
		}
		s_ev.nextBaseScanMs = 0;
		s_ev.nextRefreshMs = 0;
		botlog::debug("[EVENT] test-clear cake edible removed={}", removed);
		return fmt::format("Removed {} edible cake items on the tower's ground floor (test hook).", removed);
	}
	if (sub == "sites") {
		std::string out = "[EVENT] sites\n";
		auto line = [&](const botevent::Site &s) {
			out += fmt::format("  {} town={} stand=({},{},{}) r={} region=({},{})-({},{}) z{}-{} leg={} back={}\n", s.name, s.townId, s.stand.x, s.stand.y,
			                   s.stand.z, s.arriveRadius, s.region.x0, s.region.y0, s.region.x1, s.region.y1, s.region.z0, s.region.z1, s.legScriptId,
			                   s.backScriptId);
		};
		line(kCakeIsle);
		for (const auto &rc : kRaid) {
			line(rc.site);
		}
		line(kPumpkinSite);
		line(kGrimvaleSite);
		for (const auto &ms : kMarkSite) {
			line(ms);
		}
		line(kStampedeSite);
		for (const auto &fg : kFury) {
			line(fg.site);
			out += fmt::format("    gate=({},{},{}) home=({},{},{})\n", fg.site.gate.x, fg.site.gate.y, fg.site.gate.z, fg.site.home.x, fg.site.home.y, fg.site.home.z);
		}
		for (const auto &ls : kLbSite) {
			line(ls.site);
		}
		for (const auto &gy : kGrynch) {
			line(gy.site);
		}
		for (const auto &ss : kSantaSite) {
			line(ss);
		}
		line(kPerchtSite);
		out += fmt::format("    boat=({},{},{}) front=({},{},{}) exit=({},{},{}) home=({},{},{})\n", kPerchtSite.gate.x, kPerchtSite.gate.y, kPerchtSite.gate.z,
		                   kPerchtSite.gateFront.x, kPerchtSite.gateFront.y, kPerchtSite.gateFront.z, kWlBoatBack.x, kWlBoatBack.y, kWlBoatBack.z, kPerchtSite.home.x,
		                   kPerchtSite.home.y, kPerchtSite.home.z);
		return out;
	}
	return "Usage: /cavebot event status|on|off|force <cake|halloween|full_moon|stampede|fury_gates|lightbearer|grynch|santa|winterlight> [min]|unforce|spawn pumpkin|spawn grynch <city>|sites|lure map <city>|cake clear";
}

std::string BotEngine::eventBotCommand(BotState &bot, const std::string &argIn) {
	const std::string arg = lower(argIn);
	std::istringstream ss(arg);
	std::string sub, a1;
	ss >> sub >> a1;
	if (sub == "onrun") {
		// the core's Devovorga gates ask this (data/scripts/bot_events/devovorga.lua turnBack): a bot passes them only on a run.
		const auto it = eventRuns_.find(bot.guid);
		return it == eventRuns_.end() ? std::string("onrun none") : fmt::format("onrun {}", botevent::eventName(it->second.ev));
	}
	if (sub == "join") {
		const auto ev = botevent::eventFromName(a1);
		if (ev == EventId::NONE) {
			return "Usage: event join cake|halloween|full_moon|stampede|fury_gates|lightbearer|grynch|santa|winterlight";
		}
		if (isEventRunning(bot.guid)) {
			return fmt::format("Bot '{}' is already on an event.", bot.name);
		}
		// Take the bot over first, as `goto` does: a hunt ends in place, the walk and route are dropped.
		if (const auto player = bot.getPlayer()) {
			commandResetWalk(bot, player, /*dropCombat=*/true);
		}
		commandEndHuntInPlace(bot, "event");
		bot.state = BotAIState::IDLE;
		if (!startEventRun(bot, ev, "command", true)) {
			return fmt::format("Bot '{}' could not join '{}'.", bot.name, botevent::eventName(ev));
		}
		const auto &r = eventRuns_[bot.guid];
		const auto* site = eventSite(r);
		return fmt::format("Bot '{}' joins '{}' (stage {}) -> {}.", bot.name, botevent::eventName(ev), r.stage, site ? site->name : "?");
	}
	if (sub == "leave") {
		if (!isEventRunning(bot.guid)) {
			return fmt::format("Bot '{}' is not on an event.", bot.name);
		}
		// `leave` walks the way back (the LEAVE phase, as perform_time would); `leave now` drops the run in place.
		auto &r = eventRuns_[bot.guid];
		if (a1 == "now" || r.phase == Phase::LEAVE) {
			endEventRun(bot, "command", true);
			return fmt::format("Bot '{}' left its event (in place).", bot.name);
		}
		eventStopAttack(bot, bot.getPlayer());
		r.phase = Phase::LEAVE;
		r.lastAct = "command";
		r.leaveTries = {};
		r.virtArriveMs = 0;
		botlog::debug("[EVENT] leave bot='{}' guid={} ev={} reason=command bites={} kills={} looted={} delivered={}", bot.name, bot.guid,
		                botevent::eventName(r.ev), r.bites, r.kills, r.looted, r.delivered);
		return fmt::format("Bot '{}' leaves its event (walks the way back).", bot.name);
	}
	if (sub == "sated" || sub == "bites") {
		// TEST HOOK (#3): `sated` writes the core's own bite storages as if the bot had just taken its
		// 12th bite in the current eating window; `bites` shows them and the hunger verdict.
		const auto player = bot.getPlayer();
		if (!player) {
			return fmt::format("Bot '{}' is hibernated (no storages to touch).", bot.name);
		}
		if (sub == "sated") {
			const auto nowSec = static_cast<int32_t>(std::time(nullptr));
			player->addStorageValue(ST_WINSTART, static_cast<int32_t>(s_ev.cakeWindowStart));
			player->addStorageValue(ST_BITES, MAX_BITES);
			player->addStorageValue(ST_LASTBITE, nowSec - BITE_COOLDOWN_S - 1);
		}
		const auto b = cakeBiteRead(bot.guid, player);
		const auto h = botevent::cake::hunger(b, s_ev.cakeWindow, s_ev.cakeWindowStart, static_cast<int64_t>(std::time(nullptr)), MAX_BITES, BITE_COOLDOWN_S);
		botlog::debug("[EVENT] bites bot='{}' guid={} set={} bites={} botWindow={} window={} open={} lastBite={} hunger={}", bot.name, bot.guid,
		                sub == "sated" ? 1 : 0, b.bites, b.winStart, s_ev.cakeWindowStart, s_ev.cakeWindow ? 1 : 0, b.lastBite, botevent::cake::hungerName(h));
		return fmt::format("Bot '{}': bites={}/{} botWindow={} window={} open={} lastBite={} -> {}", bot.name, b.bites, MAX_BITES, b.winStart,
		                   s_ev.cakeWindowStart, s_ev.cakeWindow ? 1 : 0, b.lastBite, botevent::cake::hungerName(h));
	}
	if (sub == "errand") {
		// #30: the bot's Brutus errand as the core stores it (fresh read) and where it would go next.
		const auto player = bot.getPlayer();
		if (!player) {
			return fmt::format("Bot '{}' is hibernated (no KV to read).", bot.name);
		}
		bool found = false;
		const auto e = errandRead(bot.guid, player, 0, &found);
		int32_t eta[5];
		markEtas(bot.currentPos, bot.townId, eta);
		const auto mn = botevent::cake::markNext(e, s_ev.cakeBrutusActive && s_ev.brutusId != 0, eta);
		return fmt::format("Bot '{}': errand found={} runId={} started={} armed={} visited={}({}) item={} cupcake={} -> next={}{} (stage={} brutus={})", bot.name,
		                   found ? 1 : 0, s_ev.cakeRunId, e.started ? 1 : 0, e.armed ? 1 : 0, botevent::cake::markVisitedCount(e.visited),
		                   markVisitedStr(e.visited), e.item ? 1 : 0, e.cupcake ? 1 : 0, botevent::markGoalName(mn.goal),
		                   mn.city >= 0 ? std::string(" ") + kMarkCity[mn.city] : std::string(), s_ev.cakeStage, s_ev.brutusId);
	}
	if (sub == "lb") {
		// #52: the bot's torch and lit basins as the core stores them (fresh read) and where it would go next.
		const auto player = bot.getPlayer();
		if (!player) {
			return fmt::format("Bot '{}' is hibernated (no KV to read).", bot.name);
		}
		const auto &lp = lbPlayerRead(bot.guid, player, 0);
		const auto rit = eventRuns_.find(bot.guid);
		const uint16_t skip = rit != eventRuns_.end() && rit->second.ev == EventId::LIGHTBEARER ? rit->second.lbSkip : 0;
		const int32_t level = static_cast<int32_t>(player->getLevel());
		const auto n = lbNext(lp.s, bot.currentPos, bot.townId, level, skip);
		return fmt::format("Bot '{}': lightbearer torch={} given={} lit={}/10 ({}) litFound={} reach={} skip={} -> next={} basin={} site='{}' (occ={} result={})",
		                   bot.name, lp.s.hasTorch ? 1 : 0, lp.s.torchGiven ? 1 : 0, botevent::lightbearer::bits(lp.s.litMask), lbMaskStr(lp.s.litMask),
		                   lp.litFound ? 1 : 0, lbMaskStr(lbReach(level, skip)), lbMaskStr(skip), botevent::lbGoalName(n.goal), n.basin + 1,
		                   kLbSite[lbSiteFor(n)].site.name, s_ev.lbOcc, s_ev.lbResult);
	}
	if (sub == "santa") {
		// #59: the bot's present as the core stores it (fresh read) and which Santa it would visit.
		const auto player = bot.getPlayer();
		if (!player) {
			return fmt::format("Bot '{}' is hibernated (no KV to read).", bot.name);
		}
		const bool claimed = santaClaimRead(bot.guid, player, 0);
		const int32_t s = santaPick(bot.currentPos, bot.townId);
		return fmt::format("Bot '{}': santa claimed={} occ={} kvActive={} santas={}/{} bags={} -> santa='{}'", bot.name, claimed ? 1 : 0, s_xmas.occ,
		                   s_xmas.kvActive ? 1 : 0, s_xmas.santas, SANTA_N, player->getItemTypeCount(6510), s >= 0 ? kSantaCity[s].city : "-");
	}
	if (sub == "tryjoin") {
		// TEST HOOK (#3): the next-task join bin as doActivityReroll runs it, with the roll forced to 1
		// (every other gate as usual: active event, eligibility, cap, the cake bite cap).
		if (isEventRunning(bot.guid)) {
			return fmt::format("Bot '{}' is already on an event.", bot.name);
		}
		const bool joined = tryJoinEvent(bot, 1);
		return fmt::format("Bot '{}': tryjoin -> {}.", bot.name, joined ? "joined" : "refused (see [EVENT] tryjoin / full)");
	}
	const auto it = eventRuns_.find(bot.guid);
	if (it == eventRuns_.end()) {
		return fmt::format("Bot '{}': no event run.", bot.name);
	}
	if (sub == "role") {
		// TEST HOOK (cake stage 1): force the bot's role until `auto`/`clear` or the run ends (kept across
		// city switches and hibernation); `auto`/`clear` lets chooseRole pick again.
		auto &L = s_cakeLure.runs[bot.guid];
		if (a1 == "lure" || a1 == "kill") {
			L.roleSet = true;
			L.roleForced = true;
			L.role = a1 == "lure" ? botevent::cake::Role::LURE : botevent::cake::Role::KILL;
		} else if (a1 == "auto" || a1 == "clear") {
			L.roleSet = false;
			L.roleForced = false;
		} else {
			return "Usage: event role lure|kill|auto|clear";
		}
		botlog::debug("[EVENT] role bot='{}' guid={} role={} why=command", bot.name, bot.guid, a1);
		return fmt::format("Bot '{}': role {}.", bot.name, a1);
	}
	const auto &r = it->second;
	const int64_t now = OTSYS_TIME();
	std::string lure;
	if (const auto lit = s_cakeLure.runs.find(bot.guid); lit != s_cakeLure.runs.end()) {
		const auto &L = lit->second;
		lure = fmt::format(" | city='{}' role={} lure={} golem={} lures={} lureFails={} stand=({},{},{})", kRaid[std::min<uint8_t>(r.site, 4)].site.name,
		                   L.roleSet ? botevent::cake::roleName(L.role) : "-", cakeLurePhaseName(L.phase), L.golemId, L.lures, L.fails, L.stand.x, L.stand.y, L.stand.z);
	}
	return fmt::format("Bot '{}': ev={} stage={} phase={} leg={} virt={} joined={}s ago tries town:{} script:{} walk:{} stayLeft={}s act={} bites={} kills={} looted={} delivered={} target={} cake=({},{},{})",
	                   bot.name, botevent::eventName(r.ev), r.stage, botevent::phaseName(r.phase), r.phase == Phase::PERFORM ? "-" : botevent::legName(r.leg), r.virt ? 1 : 0,
	                   (now - r.joinedMs) / 1000, r.tries.town, r.tries.script, r.tries.walk,
	                   r.phase == Phase::PERFORM ? (r.performUntilMs - now) / 1000 : 0, r.lastAct, r.bites, r.kills, r.looted, r.delivered, r.targetId,
	                   r.cakePos.x, r.cakePos.y, r.cakePos.z)
	    + lure
	    + (r.stage == 3 ? fmt::format(" | mark site='{}' steps={} visited={}({}) armed={} tile=({},{},{}) talk={}", markSiteName(r.site), r.markSteps,
	                                  botevent::cake::markVisitedCount(r.markVisitedPrev), markVisitedStr(r.markVisitedPrev), r.markArmedPrev ? 1 : 0,
	                                  r.markTile.x, r.markTile.y, r.markTile.z, r.talkStep)
	                    : std::string())
	    + (r.ev == EventId::GRYNCH ? fmt::format(" | grynch city='{}' cityLive={} raided={} goal={} skip={} giveups={} arrivedLive={}",
	                                             kGrynch[std::min<size_t>(r.site, GY_CITIES - 1)].name, s_xmas.city[std::min<size_t>(r.site, GY_CITIES - 1)].live,
	                                             gyCityRaided(std::min<size_t>(r.site, GY_CITIES - 1), now) ? 1 : 0, r.gyGoalId, r.gySkip.size(), r.gyGiveups,
	                                             r.gyArrivedLive ? 1 : 0)
	                               : std::string())
	    + (r.ev == EventId::SANTA ? fmt::format(" | santa='{}' found={} claimedPrev={} talks={} talk={}", kSantaCity[std::min<size_t>(r.site, SANTA_N - 1)].city,
	                                            s_xmas.santaId[std::min<size_t>(r.site, SANTA_N - 1)] != 0 ? 1 : 0, r.santaPrev ? 1 : 0, r.santaTalkTries, r.talkStep)
	                              : std::string())
	    + (r.ev == EventId::LIGHTBEARER ? fmt::format(" | lb site='{}' litRun={} skip={} tile=({},{},{}) uses={} reachTries={} talk={}",
	                                                  kLbSite[std::min<uint8_t>(r.site, LB_SITES - 1)].site.name, r.lbLit, lbMaskStr(r.lbSkip), r.lbTile.x,
	                                                  r.lbTile.y, r.lbTile.z, r.lbTries, r.lbReachTries, r.talkStep)
	                                    : std::string());
}
