/**
 * Bot players - seasonal event strategies, decision kernel.
 *
 * Dependency-free (stdlib only): shared by the engine (bot_event.cpp) and the offline unit test
 * (development repository). It holds plain data and pure functions only, so every
 * decision a bot makes during an event can be checked without a server.
 */
#pragma once

// ============================================================================
// bot_eventcore.hpp -- seasonal event strategies.
//
// SHAPE (borrowed from AzerothCore mod-playerbots raid strategies, no code taken):
//  - one Strategy per event *stage* ("cake:golems", "cake:eat", "halloween:pumpkin"), the way
//    a raid registers one strategy per boss;
//  - each Strategy is a list of TriggerNodes {name, predicate over a Ctx snapshot, Action,
//    priority}; decide() returns the action of the highest-priority trigger that fires (the
//    raid's TriggerNode -> NextAction(ACTION_RAID + n));
//  - Multipliers say which GENERIC behaviours are switched off while the strategy runs (the
//    raid multipliers that zero out generic actions during a mechanic).
//
// The engine side builds a Ctx from the core's own event state (KV keys, player storages,
// spawned creatures) through an adapter, asks decide(), and executes the Action. Nothing in
// here re-implements an event: it only decides what a player would do next.
//
// RUN PHASES: TRAVEL (boat/carpet to the site's town) -> APPROACH (authored leg with an NPC
// ride, then a planner walk) -> PERFORM (strategy) -> LEAVE (walk/ride back, then the normal
// next-task roll). nextLeg() is stateless: it re-derives the next leg from where the bot stands,
// so a woken, displaced or half-travelled bot always continues correctly.
// ============================================================================

#include <algorithm>
#include <array>
#include <cstdint>
#include <climits>
#include <cstdlib>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace botevent {

	struct Pt {
		int32_t x = 0, y = 0, z = 0;
	};
	inline int32_t cheb(Pt a, Pt b) {
		return std::max(std::abs(a.x - b.x), std::abs(a.y - b.y));
	}

	struct Box {
		int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0, z0 = 0, z1 = 15;
		bool contains(Pt p) const {
			return p.x >= x0 && p.x <= x1 && p.y >= y0 && p.y <= y1 && p.z >= z0 && p.z <= z1;
		}
	};

	// ---- events ----------------------------------------------------------------------------
	enum class EventId : uint8_t { NONE = 0,
		                           CAKE = 1,
		                           HALLOWEEN = 2,
		                           FULL_MOON = 3,
		                           STAMPEDE = 4, // Mini World Change: Terrified Elephants east of Port Hope
		                           FURY_GATES = 5, // Mini World Change: a Fury Gate outside one of 10 cities -> the Fury Dungeon
		                           LIGHTBEARER = 6, // The Lightbearer world quest (Nov 11 -> 15): torch from Lucius, light the basins
		                           GRYNCH = 7, // Christmas: Grynch Clan Goblins raid one city (Dec 20 -> 28, christmas.lua)
		                           SANTA = 8, // Christmas: one present per occurrence from Santa Claus (Dec 12 -> 31)
		                           WINTERLIGHT = 9, // Winterlight Solstice (Dec 22 -> Jan 10): hunt Percht Island, reached by the Svargrond small boat
		                           ORCS_ISLAND = 10, // Orcsoberfest (#85): hunt the island's cows / roast porks, over the Thais tent teleport
		                           ORCS_SCHNITZEL = 11, // Orcsoberfest (#85): the Great Schnitzel Hunt, grinders from its spawns used on it
		                           ORCS_FEEDING = 12, // Orcsoberfest (#85): Orgers in the Feeding Grounds, their food fed to the porker
		                           DEVO_INCARNATION = 13, // Rise of Devovorga (#68): an incarnation in its lair, through its surface portal
		                           DEVO_REWARD = 14, // Rise of Devovorga (#68): the reward room's chest after the win
		                           NIM_HEIST = 15, // Nimmersatt's Lair (#68): Rascalio's boat, the snow heaps, snowballs at the Lava Wall
		                           LCS_ROUND = 16, // Last Creep Standing (#68): Casper's wand, Kurik's round on the stage
		                           PD_SCUM = 17, // A Pirate's Death (#68): Smaralda's soul mark and scum bag, scum caught in the raid
		                           PD_CREW = 18, // A Pirate's Death (#68): a crew of four on the switches, the journey's deck jobs
		                           ORCS_GAMES = 19, // Orcsoberfest (#89 #87 #92 #95 #96): the island's minigames, one lane at a time
		                           ORCS_FEAST = 20, // Orcsoberfest (#104): King Chuck's feast, a bot team of 1-5 when no real player wants it
		                           DEVO_GIRL = 21, // Rise of Devovorga (#68) stage 1: greet A Beautiful Girl in the Vengoth lair
		                           DEVO_LAIR = 22, // Rise of Devovorga (#68) stage 3: blooms, spawns, the cocoon and Devovorga in the lair
		                           SPRING_NESTS = 23, // Spring into Life: the hidden nests of the bot's town, each used once an occurrence
		                           ANNI_PINATA = 24, // Tibia Anniversary: party time, the Pinata Dragons around Thais
		                           ANNI_RAGS = 25, // Tibia Anniversary: old rags from the bot's hunts stuffed on the sewing table
		                           BEW_CAULDRON = 26, // Bewitched: the phase's ingredient into the witches' cauldron, the Bane Bringer raid
		                           VINTAGE_CELLAR = 27, // Annual Autumn Vintage: Emilie -> the cellar: moulds, treading, sugar, water, pests
		                           COLOURS_TAG = 28, // The Colours of Magic: envelope, mark yourself, tag a player of another colour
		                           LULLABY_INFANT = 29, // Demon's Lullaby: the Demon Mother's infant and the wishes a bot can fulfil
		                           COUNT = 30 };
	inline const char* eventName(EventId e) {
		switch (e) {
			case EventId::CAKE:
				return "cake";
			case EventId::HALLOWEEN:
				return "halloween";
			case EventId::FULL_MOON:
				return "full_moon";
			case EventId::STAMPEDE:
				return "stampede";
			case EventId::FURY_GATES:
				return "fury_gates";
			case EventId::LIGHTBEARER:
				return "lightbearer";
			case EventId::GRYNCH:
				return "grynch";
			case EventId::SANTA:
				return "santa";
			case EventId::WINTERLIGHT:
				return "winterlight";
			case EventId::ORCS_ISLAND:
				return "orcs_island";
			case EventId::ORCS_SCHNITZEL:
				return "orcs_schnitzel";
			case EventId::ORCS_FEEDING:
				return "orcs_feeding";
			case EventId::DEVO_INCARNATION:
				return "devo_incarnation";
			case EventId::DEVO_REWARD:
				return "devo_reward";
			case EventId::NIM_HEIST:
				return "nim_heist";
			case EventId::LCS_ROUND:
				return "lcs_round";
			case EventId::PD_SCUM:
				return "pd_scum";
			case EventId::PD_CREW:
				return "pd_crew";
			case EventId::ORCS_GAMES:
				return "orcs_games";
			case EventId::ORCS_FEAST:
				return "orcs_feast";
			case EventId::DEVO_GIRL:
				return "devo_girl";
			case EventId::DEVO_LAIR:
				return "devo_lair";
			case EventId::SPRING_NESTS:
				return "spring_nests";
			case EventId::ANNI_PINATA:
				return "anni_pinata";
			case EventId::ANNI_RAGS:
				return "anni_rags";
			case EventId::BEW_CAULDRON:
				return "bew_cauldron";
			case EventId::VINTAGE_CELLAR:
				return "vintage_cellar";
			case EventId::COLOURS_TAG:
				return "colours_tag";
			case EventId::LULLABY_INFANT:
				return "lullaby_infant";
			default:
				return "none";
		}
	}
	inline EventId eventFromName(const std::string &s) {
		if (s == "cake" || s == "a_piece_of_cake" || s == "apieceofcake") {
			return EventId::CAKE;
		}
		if (s == "halloween" || s == "pumpkin") {
			return EventId::HALLOWEEN;
		}
		if (s == "full_moon" || s == "fullmoon" || s == "moon" || s == "grimvale") {
			return EventId::FULL_MOON;
		}
		if (s == "stampede" || s == "mwc_stampede" || s == "elephants") {
			return EventId::STAMPEDE;
		}
		if (s == "fury_gates" || s == "fury_gate" || s == "mwc_fury_gates" || s == "fury") {
			return EventId::FURY_GATES;
		}
		if (s == "lightbearer" || s == "basins" || s == "basin" || s == "torch") {
			return EventId::LIGHTBEARER;
		}
		if (s == "grynch" || s == "goblins" || s == "grynch_raid" || s == "xmas_raid") {
			return EventId::GRYNCH;
		}
		if (s == "santa" || s == "santa_claus" || s == "present" || s == "christmas" || s == "xmas") {
			return EventId::SANTA;
		}
		if (s == "winterlight" || s == "percht" || s == "percht_island" || s == "solstice") {
			return EventId::WINTERLIGHT;
		}
		if (s == "orcs_island" || s == "orcsoberfest" || s == "orcs" || s == "island") {
			return EventId::ORCS_ISLAND;
		}
		if (s == "orcs_schnitzel" || s == "schnitzel" || s == "grinder") {
			return EventId::ORCS_SCHNITZEL;
		}
		if (s == "orcs_feeding" || s == "feeding" || s == "porker" || s == "orgers") {
			return EventId::ORCS_FEEDING;
		}
		if (s == "devo_incarnation" || s == "devovorga" || s == "devo" || s == "incarnation") {
			return EventId::DEVO_INCARNATION;
		}
		if (s == "devo_reward" || s == "devo_chest" || s == "reward_room") {
			return EventId::DEVO_REWARD;
		}
		if (s == "nim_heist" || s == "nimmersatt" || s == "nim" || s == "heist" || s == "snowball") {
			return EventId::NIM_HEIST;
		}
		if (s == "lcs_round" || s == "last_creep_standing" || s == "lcs" || s == "creep" || s == "kurik") {
			return EventId::LCS_ROUND;
		}
		if (s == "pd_scum" || s == "pirates_death" || s == "pd" || s == "scum" || s == "smaralda") {
			return EventId::PD_SCUM;
		}
		if (s == "pd_crew" || s == "crew" || s == "journey" || s == "ghost_ship") {
			return EventId::PD_CREW;
		}
		if (s == "orcs_games" || s == "games" || s == "minigames" || s == "whack" || s == "hammer" || s == "sausage" || s == "race" || s == "fishing") {
			return EventId::ORCS_GAMES;
		}
		if (s == "orcs_feast" || s == "feast" || s == "king_chuck" || s == "chuck") {
			return EventId::ORCS_FEAST;
		}
		if (s == "devo_girl" || s == "girl" || s == "devo_wake") {
			return EventId::DEVO_GIRL;
		}
		if (s == "devo_lair" || s == "devo_stage3" || s == "cocoon" || s == "blooms") {
			return EventId::DEVO_LAIR;
		}
		if (s == "spring_nests" || s == "spring_into_life" || s == "spring" || s == "nests") {
			return EventId::SPRING_NESTS;
		}
		if (s == "anni_pinata" || s == "anniversary" || s == "pinata" || s == "pinatas" || s == "party") {
			return EventId::ANNI_PINATA;
		}
		if (s == "anni_rags" || s == "rags" || s == "sewing_table") {
			return EventId::ANNI_RAGS;
		}
		if (s == "bew_cauldron" || s == "bewitched" || s == "cauldron" || s == "witches") {
			return EventId::BEW_CAULDRON;
		}
		if (s == "vintage_cellar" || s == "autumn_vintage" || s == "vintage" || s == "winterberries" || s == "vat") {
			return EventId::VINTAGE_CELLAR;
		}
		if (s == "colours_tag" || s == "colours_of_magic" || s == "colours" || s == "wizards" || s == "powder") {
			return EventId::COLOURS_TAG;
		}
		if (s == "lullaby_infant" || s == "demons_lullaby" || s == "lullaby" || s == "infant" || s == "demon_infant") {
			return EventId::LULLABY_INFANT;
		}
		return EventId::NONE;
	}

	enum class Phase : uint8_t { TRAVEL,
		                         APPROACH,
		                         PERFORM,
		                         LEAVE };
	inline const char* phaseName(Phase p) {
		switch (p) {
			case Phase::TRAVEL:
				return "TRAVEL";
			case Phase::APPROACH:
				return "APPROACH";
			case Phase::PERFORM:
				return "PERFORM";
			default:
				return "LEAVE";
		}
	}

	// ---- sites and legs ----------------------------------------------------------------------
	// A site is served from one town. `region` is the area from which the rest is a plain walk
	// (for Cake Keep Isle: Cormaya + the isle, i.e. past the boat). `legScriptId` is an authored
	// one-shot leg (hunt_scripts.csv, category traveling, town 0) from the town into the region,
	// carrying the NPC ride; 0 = the town itself is inside the region (walk).
	struct Site {
		const char* name = "";
		uint32_t townId = 0;
		Box region;
		uint32_t legScriptId = 0;
		Pt stand;
		int32_t arriveRadius = 3;
		// Way back (LEAVE): authored leg out of the region (0 = just walk to `home`).
		uint32_t backScriptId = 0;
		Pt home;
		// A walk-on gate into the region (MoveEvent tile, e.g. a Fury Gate, aid 9710): from <= 2 tiles of it
		// the bot steps onto it (Leg::STEP) and the core's script moves it in. {0,0,0} = none.
		Pt gate;
		// The tile in front of the gate, for a site with a gate and no authored leg (Percht Island: the
		// Svargrond small boat): in the site's town the WALK leg goes here, not to the stand behind the gate.
		Pt gateFront;
		// #68/#85 routes: the authored leg only gets the bot near the gate (an Orcsoberfest cauldron, which lands
		// on any free tile within 4 of its spot): once it has run, a WALK leg goes on to gateFront and the step
		// starts from GATE_FRONT_REACH, as for a site with no authored leg (the leg is not re-run).
		bool legThenWalk = false;
	};

	enum class Leg : uint8_t { ARRIVED,
		                       WALK,
		                       SCRIPT,
		                       TOWN,
		                       STUCK,
		                       STEP }; // step onto the site's walk-on gate (Site::gate)
	inline const char* legName(Leg l) {
		switch (l) {
			case Leg::ARRIVED:
				return "arrived";
			case Leg::WALK:
				return "walk";
			case Leg::SCRIPT:
				return "script";
			case Leg::TOWN:
				return "town";
			case Leg::STEP:
				return "step";
			default:
				return "stuck";
		}
	}

	// Where a WALK leg goes: the stand, or, outside the region of a site behind a gate with no authored
	// leg, the tile in front of the gate (the step onto the gate follows from there).
	inline bool walksToFront(const Site &s) {
		return s.legScriptId == 0 || s.legThenWalk;
	}
	inline Pt walkGoal(const Site &s, Pt bot) {
		if (s.gate.x != 0 && s.gateFront.x != 0 && walksToFront(s) && !s.region.contains(bot)) {
			return s.gateFront;
		}
		return s.stand;
	}

	inline constexpr uint8_t MAX_TOWN_TRIES = 2;
	inline constexpr uint8_t MAX_SCRIPT_TRIES = 2;
	inline constexpr uint8_t MAX_WALK_TRIES = 4;
	inline constexpr uint8_t MAX_STEP_TRIES = 6;
	inline constexpr int32_t GATE_FRONT_REACH = 4; // tiles from a gate with a front tile (no authored leg) at which the step starts // gate steps (a refused step: the core bounced the bot)

	struct LegTries {
		uint8_t town = 0, script = 0, walk = 0;
		uint8_t step = 0;
	};

	// Stateless: what to do next from here. ARRIVED once the bot stands within arriveRadius of the
	// stand on its floor. Inside the region the rest is a planner walk. Outside it: first get to the
	// site's town (boat/carpet travel), then take the authored leg into the region, else walk.
	inline Leg nextLeg(const Site &s, uint32_t botTown, Pt bot, const LegTries &t) {
		if (bot.z == s.stand.z && cheb(bot, s.stand) <= s.arriveRadius) {
			return Leg::ARRIVED;
		}
		if (s.region.contains(bot)) {
			return t.walk < MAX_WALK_TRIES ? Leg::WALK : Leg::STUCK;
		}
		// Next to the site's walk-on gate (the authored leg ends on the tile beside it): step on it. A site
		// with no leg reaches the gate by a planner walk to its front tile, which stops up to 3 tiles short
		// (debug arm 1, Percht Island: (32326,31108,7), 3 from the boat), hence the wider reach there; the
		// step walks the last tiles itself (goTo next to the gate).
		if (s.gate.x != 0 && bot.z == s.gate.z && cheb(bot, s.gate) <= ((s.gateFront.x != 0 && walksToFront(s)) ? GATE_FRONT_REACH : 2)) {
			return t.step < MAX_STEP_TRIES ? Leg::STEP : Leg::STUCK;
		}
		if (botTown != s.townId) {
			return t.town < MAX_TOWN_TRIES ? Leg::TOWN : Leg::STUCK;
		}
		if (s.legScriptId != 0 && !(s.legThenWalk && t.script > 0)) {
			return t.script < MAX_SCRIPT_TRIES ? Leg::SCRIPT : Leg::STUCK;
		}
		return t.walk < MAX_WALK_TRIES ? Leg::WALK : Leg::STUCK;
	}

	// Virtual (hibernated) approach: nobody watches, so the trip is a timer. Same order of
	// magnitude as an awake trip: ~0.4 s per tile walked plus ~45 s per boat ride, 20 s floor,
	// 20 min ceiling.
	inline int64_t virtualEtaMs(int32_t tiles, uint8_t rides) {
		const int64_t ms = static_cast<int64_t>(std::max(0, tiles)) * 400 + static_cast<int64_t>(rides) * 45000;
		return std::clamp<int64_t>(ms, 20000, 20 * 60 * 1000);
	}

	// ---- join roll ---------------------------------------------------------------------------
	struct Eligibility {
		int32_t minLevel = 0;
		int32_t maxLevel = 0; // 0 = no cap
		bool premium = false;
		uint8_t vocMask = 0; // bits 1 MS, 2 ED, 4 RP, 8 EK, 16 MK; 0 = every vocation
		int32_t minMaxHp = 0; // the bot's max health must reach this (a boss whose area hits outdo a level floor)
		bool promoted = false; // a promoted vocation only (the Fury Gate refuses others); verdict VOCATION
	};
	struct JoinIn {
		bool enabled = true;
		bool active = false;
		int32_t level = 0;
		int32_t maxHp = 0;
		bool premium = true;
		uint8_t vocBit = 0;
		int32_t running = 0;
		int32_t cap = 0;
		int32_t chancePct = 0;
		int32_t roll = 100; // 1..100
		bool limitReached = false; // the bot is at this event's own per-player limit (cake: 12 bites this window)
		bool promoted = true;
	};
	enum class Join : uint8_t { YES,
		                        OFF,
		                        INACTIVE,
		                        LEVEL,
		                        PREMIUM,
		                        VOCATION,
		                        CAP,
		                        ROLL,
		                        FULL };
	inline const char* joinName(Join j) {
		static const char* n[] = { "yes", "off", "inactive", "level", "premium", "vocation", "cap", "roll", "full" };
		return n[static_cast<uint8_t>(j)];
	}
	// Max health of a level-L character by vocation bit (the vocations.xml gains: 185 hp at level 8,
	// then +5 MS/ED, +10 RP/MK, +15 EK per level). For a hibernated bot, which has no Player to ask;
	// gear (+hp items) is ignored, so the estimate errs low, i.e. on the side of not joining.
	inline int32_t estimatedMaxHp(uint8_t vocBit, int32_t level) {
		const int32_t gain = (vocBit & 8) ? 15 : (vocBit & (4 | 16)) ? 10 : 5;
		return 185 + std::max(0, level - 8) * gain;
	}
	// Order matters only for telemetry: the cheapest world-wide reasons first.
	inline Join decideJoin(const Eligibility &e, const JoinIn &in) {
		if (!in.enabled) {
			return Join::OFF;
		}
		if (!in.active) {
			return Join::INACTIVE;
		}
		// LEVEL also covers the max-health floor (the "strong enough" verdict; telemetry keeps 8 slots).
		if (in.level < e.minLevel || (e.maxLevel > 0 && in.level > e.maxLevel) || in.maxHp < e.minMaxHp) {
			return Join::LEVEL;
		}
		if (e.premium && !in.premium) {
			return Join::PREMIUM;
		}
		if (e.vocMask != 0 && (e.vocMask & in.vocBit) == 0) {
			return Join::VOCATION;
		}
		if (e.promoted && !in.promoted) {
			return Join::VOCATION;
		}
		if (in.limitReached) {
			return Join::FULL;
		}
		if (in.cap > 0 && in.running >= in.cap) {
			return Join::CAP;
		}
		if (in.chancePct <= 0 || in.roll > in.chancePct) {
			return Join::ROLL;
		}
		return Join::YES;
	}

	// ---- A Piece of Cake stage 3: Brutus' "mark" errand --------------
	// Where the errand sends the bot next (cake::markNext): the cake base on the isle, one city's
	// extraction machine, Brutus for the reward, nothing (DONE), or nothing until Brutus is there.
	enum class MarkGoal : uint8_t { ISLE,
		                            MACHINE,
		                            BRUTUS,
		                            DONE,
		                            WAIT_BRUTUS };
	inline const char* markGoalName(MarkGoal g) {
		static const char* n[] = { "isle", "machine", "brutus", "done", "wait_brutus" };
		return n[static_cast<uint8_t>(g)];
	}

	// The Lightbearer errand: a torch from Lucius, then one basin after another.
	enum class LbGoal : uint8_t { LUCIUS,
		                          BASIN,
		                          DONE };
	inline const char* lbGoalName(LbGoal g) {
		static const char* n[] = { "lucius", "basin", "done" };
		return n[static_cast<uint8_t>(g)];
	}

	// ---- strategy brain ----------------------------------------------------------------------
	// Snapshot the engine fills before each decision. Fields not used by a strategy stay default.
	struct Ctx {
		bool active = false; // the event (this stage) is running in the world, or forced
		int32_t stage = 0;
		int32_t hpPct = 100;
		int32_t retreatHpPct = 35;
		int64_t performLeftMs = 0;
		// cake stage 1
		int32_t substancesHeld = 0;
		bool golemInView = false; // a golem this bot may attack (not claimed by a lurer)
		bool lootableCorpse = false;
		bool killAllowed = true; // the city's lure reserve leaves golems to kill (killAllowed())
		bool lureRole = false; // this bot lures (chooseRole())
		bool lureCandidate = false; // a golem it could start luring
		bool lureBusy = false; // a lure is in progress (aggro / drag / dance)
		int32_t cityGolems = -1; // live golems in the run's city (-1 = unknown)
		int32_t otherCityGolems = 0; // live golems in the other raid cities
		bool lureSurplus = false; // no lure slot and no kill left for this bot in its city (cake::lurerCap)
		int32_t lureSlotsElsewhere = 0; // free lurer slots in the cities it may still switch to
		// cake stage 2
		int32_t bitesThisWindow = 0;
		int32_t maxBites = 12;
		int32_t biteCooldownLeftSec = 0;
		bool edibleInReach = false;
		bool edibleKnown = false;
		// halloween
		bool targetInView = false;
		bool engaged = false;
		bool targetGone = false;
		int64_t searchLeftMs = 0;
		// cake stage 3 (the mark errand; the errand itself lives in the player's KV, the core owns it)
		MarkGoal markGoal = MarkGoal::ISLE;
		bool markAtGoal = false; // the bot is at the goal's site (isle / that city / next to Brutus)
		bool markArmed = false; // stepped on the cake base, no machine visited since (the "mark")
		bool markHelpWanted = false; // Brutus is there and the bot has not asked him for the errand
		bool markTalking = false; // a Brutus dialog is in progress
		// the lightbearer errand (#52): the world's basins live in KV `lightbearer`, the bot's own
		// lit basins in its player KV; the core owns both
		LbGoal lbGoal = LbGoal::DONE;
		bool lbAtGoal = false; // the run's site is the goal's site (Lucius / that basin)
		bool lbTalking = false; // a Lucius dialog is in progress
		// christmas (#59): the Grynch raid (targetInView / engaged as halloween) and the Santa visit
		bool goblinKnown = false; // a live goblin of the run's city the bot has not given up (scan, any floor)
		bool santaClaimed = false; // the core recorded this occurrence's present for the bot (player KV)
		bool santaNear = false; // Santa Claus is within talk reach (2 tiles, same floor)
		bool santaTalking = false; // a Santa dialog is in progress
		// orcsoberfest (#85): the Great Schnitzel Hunt (the core keeps the points in the player KV)
		bool grinderHeld = false; // a Schnitzel Meat Grinder in the bot's backpack
		bool grinderKnown = false; // a grinder on a lair tile that no other bot has claimed
		bool bossInView = false; // The Great Schnitzel in sight (the grinder is used from any distance in sight)
		bool pointsFull = false; // 50 Schnitzel Points (the core refuses more)
		// the Feeding Grounds and the porker (#85)
		int32_t foodHeld = 0; // porker food items in the backpack (they vanish 180 s after they appear)
		bool foodKnown = false; // porker food on a tile in view, nobody else after it
		bool feedDue = false; // the food is to be fed now (enough held, the oldest getting stale, or time up)
		bool feedable = false; // the porker takes this bot's food (a sty with a porker, no cooldown)
		bool atWork = true; // the bot is where its work is (the cave for the Orger hunt); false = ENTER first
		// rise of devovorga (#68): the reward room
		bool chestDue = false; // an unclaimed chest the bot may open (level) in the room it stands in
		bool workDone = false; // the errand is over (the chest taken)
		// #68 Nimmersatt's Lair / Last Creep Standing / A Pirate's Death: an NPC dialog in progress (Rascalio, Casper,
		// Smaralda), shared by the three
		bool npcTalking = false;
		// nimmersatt: the snowball (event item, 60 s life) and the Lava Wall in throwing reach (6 tiles, sight)
		bool snowballHeld = false;
		bool wallInReach = false;
		// last creep standing: the bot is in the round (on the stage or in a side room), its form, the side room
		bool lcsWand = false; // a Shapechanger in the backpack
		bool lcsInRound = false; // on the stage (z11 box): the round has it
		bool lcsOnWhite = false; // on one of the 3x3 white start tiles
		bool lcsFormKnown = false; // the wand's form is on it (outfit), the gate is known
		bool lcsSafe = false; // in a side room (the gate took it this cycle)
		bool lcsDone = false; // the round is over for this bot (kicked to Casper's room, or in the reward room)
		// Calendar events (cal::, bot_event.cpp eventCalPerform): one shape for the six, the engine says what each means
		bool calDone = false; // nothing left for this bot (nests found, rags in, phase full, joined, wish heard and out of reach)
		bool calWork = false; // the event's job is in reach now (a nest, the table, the cauldron, a vat tile, a tag, a wish)
		bool calFight = false; // a foe of the event in view (a Pinata Dragon, a Bane Bringer, a Berrypest)
		bool calTalking = false; // an NPC dialog is in progress (finished first)
		bool calNeedTalk = false; // the next step is an NPC (Emilie, Gruffy, the Demon Mother)
		// a pirate's death: the bot's own errand (player KV `pirates_death`: mark, scum, bag, joined) and the town raid
		bool pdMark = false; // Smaralda revealed the soul mark this occurrence
		bool pdBag = false; // a Scum Bag in the backpack
		int32_t pdScum = 0; // scum caught this occurrence (5 = enough)
		bool pdJoined = false; // told Smaralda "join" with 5 scum (the crystal ball takes it)
		bool scumInView = false; // a Spectral Scum within 7 on the bot's floor that the town's reserve leaves to bots
		bool scumLeft = true; // some raid town has scum beyond the players' reserve
		// the crew: on the ship (z11-14 box), the crew is ready on the switches, this bot pulls
		bool onShip = false;
		bool journeyOver = false; // was on the ship and is back in the cave
		bool crewReady = false; // four of one mark on the switches, all on a crew run, no real player in the cave
		bool puller = false; // the crew's first (switch 0): it pulls the lever
		// orcsoberfest minigames + King Chuck's feast (#89 #87 #92 #95 #96 #104): lanes shared with real players
		bool laneYield = false; // a real player waits for / uses the lane this bot holds or heads to: hand it back
		bool gameOn = false; // a round with this bot in it runs (the whack field, a booth, the race track, the feast)
		bool gamePicked = false; // a game is chosen and the bot heads there / waits in its queue room
		bool gamesDone = false; // every game is on this bot's cooldown or held by real players: nothing left to play
		// rise of devovorga stage 1 (#68): the girl
		bool npcNear = false; // the NPC to talk to is within talk reach
		bool talking = false; // a dialog this run started is in progress
	};

	enum class Act : uint8_t { WAIT,
		                       LEAVE,
		                       RETREAT,
		                       EAT,
		                       WALK_TO_CAKE,
		                       ATTACK,
		                       SEARCH,
		                       LOOT,
		                       DELIVER,
		                       PATROL,
		                       LURE,
		                       SWITCH_CITY,
		                       MARK_STEP, // step on the goal tile (cake base / extraction machine)
		                       MARK_TALK, // Brutus: ask for the errand, or claim the reward
		                       MARK_GO, // head for the next errand site
		                       LB_TALK, // Lucius: ask for the magical torch
		                       LB_LIGHT, // use the torch on the basin
		                       LB_GO, // head for the next basin (or to Lucius)
		                       SANTA_TALK, // Santa Claus: hi, present (his own keywords)
		                       PICKUP, // #85: take an item off the floor (a schnitzel grinder, porker food)
		                       GRIND, // #85: use a grinder on The Great Schnitzel
		                       FEED, // #85: carry the food to the sty and use it on the porker
		                       ENTER, // #85: back to where the work is (the Feeding Grounds teleport)
		                       OPEN_CHEST, // #68: open a reward chest
		                       TALK, // #68: an NPC dialog (Rascalio's passage, Casper's wand, Smaralda's mark / bag / join)
		                       FETCH, // #68 nimmersatt: a snowball from a snow heap
		                       CARRY, // #68 nimmersatt: the snowball to a throwing spot (6 tiles, sight)
		                       THROW, // #68 nimmersatt: the snowball "used with" the Lava Wall
		                       USE_WAND, // #68 last creep standing: the Shapechanger on the white floor
		                       GATE, // #68 last creep standing: into the teleporter of the bot's form
		                       CATCH, // #68 a pirate's death: the scum bag used on a Spectral Scum
		                       PULL, // #68 a pirate's death: the cave lever (the crew on the switches)
		                       DECK_JOB, // #68 a pirate's death: the crew member's deck job on the ship
		                       PLAY, // #89..#104: the next move of the game / feast stage the bot is in (or heading to)
		                       YIELD, // #89..#104: hand a single lane back to a real player (leave its room / the round)
		                       GREET }; // #68 stage 1: greet the NPC (A Beautiful Girl: hi .. bye)
	inline const char* actName(Act a) {
		static const char* n[] = { "wait", "leave", "retreat", "eat", "walk_to_cake", "attack", "search", "loot", "deliver", "patrol", "lure", "switch_city",
			                       "mark_step", "mark_talk", "mark_go", "lb_talk", "lb_light", "lb_go", "santa_talk", "pickup", "grind", "feed", "enter", "open_chest",
			                       "talk", "fetch", "carry", "throw", "use_wand", "gate", "catch", "pull", "deck_job", "play", "yield", "greet" };
		return n[static_cast<uint8_t>(a)];
	}

	using Pred = bool (*)(const Ctx &);
	struct TriggerNode {
		const char* name;
		Pred when;
		Act act;
		uint16_t prio;
	};

	// Generic behaviours a strategy switches off while it runs.
	struct Multipliers {
		bool noIdleDefend = false; // the strategy fights on its own terms
		bool noCorpseLoot = false; // the cosmetic corpse-open of the generic loot pass
		bool noReroll = true; // the next-task roll waits for LEAVE
		// #31 stay-until-done: a bot already performing does not leave when the event (or its raid window)
		// reads as over while the event's work is still there; it leaves when the work is gone, its run time
		// is up, or a safety exit fires (low hp, death, stranded). The engine decides what "work" is per event.
		bool stayUntilDone = false;
	};

	struct Strategy {
		const char* name;
		std::vector<TriggerNode> nodes;
		Multipliers mult;
	};

	struct Decision {
		Act act = Act::WAIT;
		const char* why = "default";
	};

	inline Decision decide(const Strategy &s, const Ctx &c) {
		const TriggerNode* best = nullptr;
		for (const auto &n : s.nodes) {
			if ((best == nullptr || n.prio > best->prio) && n.when(c)) {
				best = &n;
			}
		}
		return best ? Decision { best->act, best->name } : Decision {};
	}

	// ---- the strategies ------------------------------------------------------------------------
	namespace pred {
		inline bool over(const Ctx &c) {
			return !c.active && !c.engaged;
		}
		inline bool lowHp(const Ctx &c) {
			return c.hpPct < c.retreatHpPct;
		}
		inline bool timeUp(const Ctx &c) {
			return c.performLeftMs <= 0;
		}
		// cake stage 1
		inline bool deliverReady(const Ctx &c) {
			return c.substancesHeld > 0 && (!c.golemInView || c.substancesHeld >= 5);
		}
		inline bool golem(const Ctx &c) {
			return c.golemInView && c.killAllowed && !c.lureRole;
		}
		inline bool lureBusy(const Ctx &c) {
			return c.lureBusy;
		}
		inline bool lureStart(const Ctx &c) {
			return c.lureRole && c.lureCandidate;
		}
		inline bool cityEmpty(const Ctx &c) {
			return c.cityGolems == 0 && c.otherCityGolems > 0;
		}
		inline bool surplusMove(const Ctx &c) {
			return c.lureSurplus && c.lureSlotsElsewhere > 0;
		}
		inline bool surplusLeave(const Ctx &c) {
			return c.lureSurplus && c.lureSlotsElsewhere <= 0;
		}
		inline bool corpse(const Ctx &c) {
			return c.lootableCorpse;
		}
		inline bool always(const Ctx &) {
			return true;
		}
		// cake stage 2
		inline bool biteCap(const Ctx &c) {
			return c.bitesThisWindow >= c.maxBites;
		}
		inline bool cooldown(const Ctx &c) {
			return c.biteCooldownLeftSec > 0;
		}
		inline bool edibleReach(const Ctx &c) {
			return c.edibleInReach;
		}
		inline bool edibleKnown(const Ctx &c) {
			return c.edibleKnown;
		}
		// halloween
		inline bool killed(const Ctx &c) {
			return c.engaged && c.targetGone;
		}
		inline bool target(const Ctx &c) {
			return c.targetInView;
		}
		inline bool searching(const Ctx &c) {
			return c.searchLeftMs > 0;
		}
		// cake stage 3
		inline bool markTalking(const Ctx &c) {
			return c.markTalking;
		}
		inline bool markDone(const Ctx &c) {
			return c.markGoal == MarkGoal::DONE;
		}
		inline bool markWaitBrutus(const Ctx &c) {
			return c.markGoal == MarkGoal::WAIT_BRUTUS;
		}
		inline bool markClaim(const Ctx &c) {
			return c.markGoal == MarkGoal::BRUTUS && c.markAtGoal;
		}
		// The run's time is only checked between trips: a bot with the mark on it takes it to a
		// machine first (the run then ends in that city, not halfway across the world), and a bot
		// that has just reached the isle steps on the base before it goes (debug arm: a run that ran
		// out on arrival walked the isle trip for nothing).
		inline bool markTimeUp(const Ctx &c) {
			return c.performLeftMs <= 0 && !c.markArmed && !(c.markAtGoal && c.markGoal == MarkGoal::ISLE);
		}
		inline bool markHelp(const Ctx &c) {
			return c.markHelpWanted && c.markAtGoal && c.markGoal == MarkGoal::ISLE;
		}
		inline bool markStep(const Ctx &c) {
			return c.markAtGoal && (c.markGoal == MarkGoal::ISLE || c.markGoal == MarkGoal::MACHINE);
		}
		inline bool markGo(const Ctx &c) {
			return !c.markAtGoal && (c.markGoal == MarkGoal::ISLE || c.markGoal == MarkGoal::MACHINE || c.markGoal == MarkGoal::BRUTUS);
		}
		// the lightbearer errand (#52)
		inline bool lbTalking(const Ctx &c) {
			return c.lbTalking;
		}
		inline bool lbDone(const Ctx &c) {
			return c.lbGoal == LbGoal::DONE;
		}
		// The run's time is checked between trips only: a bot standing at a basin lights it first.
		inline bool lbTimeUp(const Ctx &c) {
			return c.performLeftMs <= 0 && !c.lbAtGoal;
		}
		inline bool lbAsk(const Ctx &c) {
			return c.lbGoal == LbGoal::LUCIUS && c.lbAtGoal;
		}
		inline bool lbLight(const Ctx &c) {
			return c.lbGoal == LbGoal::BASIN && c.lbAtGoal;
		}
		inline bool lbGo(const Ctx &c) {
			return c.lbGoal != LbGoal::DONE && !c.lbAtGoal;
		}
		// christmas (#59)
		inline bool goblinKnown(const Ctx &c) {
			return c.goblinKnown;
		}
		inline bool santaTalking(const Ctx &c) {
			return c.santaTalking;
		}
		inline bool santaClaimed(const Ctx &c) {
			return c.santaClaimed;
		}
		inline bool santaNear(const Ctx &c) {
			return c.santaNear;
		}
		// The run's time does not cut a bot that stands next to Santa: it asks first.
		inline bool santaTimeUp(const Ctx &c) {
			return c.performLeftMs <= 0 && !c.santaNear;
		}
		// orcsoberfest (#85)
		inline bool pointsFull(const Ctx &c) {
			return c.pointsFull && !c.grinderHeld;
		}
		inline bool grind(const Ctx &c) {
			return c.grinderHeld && c.bossInView && !c.pointsFull;
		}
		inline bool grinderKnown(const Ctx &c) {
			return c.grinderKnown && !c.grinderHeld && !c.pointsFull;
		}
		// A run whose time is up still feeds what it carries first (the food is gone in 3 minutes anyway).
		inline bool feedTimeUp(const Ctx &c) {
			return c.performLeftMs <= 0 && !(c.foodHeld > 0 && c.feedable);
		}
		inline bool feedDue(const Ctx &c) {
			return c.feedDue && c.foodHeld > 0 && c.feedable;
		}
		inline bool foodKnown(const Ctx &c) {
			return c.foodKnown && c.atWork;
		}
		inline bool notAtWork(const Ctx &c) {
			return !c.atWork;
		}
		inline bool targetAtWork(const Ctx &c) {
			return c.targetInView && c.atWork;
		}
		// rise of devovorga (#68)
		inline bool workDone(const Ctx &c) {
			return c.workDone;
		}
		inline bool chestDue(const Ctx &c) {
			return c.chestDue;
		}
		inline bool errandTimeUp(const Ctx &c) {
			return c.performLeftMs <= 0 && !c.chestDue;
		}
		// #68 the three world tasks
		inline bool npcTalking(const Ctx &c) {
			return c.npcTalking;
		}
		inline bool notAtWorkIdle(const Ctx &c) {
			return !c.atWork && !c.snowballHeld;
		}
		// nimmersatt: a snowball in hand is thrown before the run ends (it melts in 60 s anyway)
		inline bool nimTimeUp(const Ctx &c) {
			return c.performLeftMs <= 0 && !c.snowballHeld;
		}
		inline bool nimThrow(const Ctx &c) {
			return c.snowballHeld && c.wallInReach;
		}
		inline bool nimCarry(const Ctx &c) {
			return c.snowballHeld && !c.wallInReach;
		}
		inline bool nimFetch(const Ctx &c) {
			return !c.snowballHeld && c.atWork;
		}
		// last creep standing
		inline bool lcsDone(const Ctx &c) {
			return c.lcsDone;
		}
		// Calendar events
		inline bool calDone(const Ctx &c) {
			return c.calDone;
		}
		inline bool calWork(const Ctx &c) {
			return c.calWork;
		}
		inline bool calFight(const Ctx &c) {
			return c.calFight;
		}
		inline bool calTalking(const Ctx &c) {
			return c.calTalking;
		}
		inline bool calNeedTalk(const Ctx &c) {
			return c.calNeedTalk;
		}
		// The run's time does not cut a dialog or a fight already started (the NPC is answered, the foe finished).
		inline bool calTimeUp(const Ctx &c) {
			return c.performLeftMs <= 0 && !c.calTalking && !c.calFight;
		}
		inline bool calLowHp(const Ctx &c) {
			return c.calFight && c.hpPct < c.retreatHpPct;
		}
		inline bool lcsGate(const Ctx &c) {
			return c.lcsInRound && !c.lcsSafe && c.lcsFormKnown;
		}
		inline bool lcsUseWand(const Ctx &c) {
			return c.lcsInRound && !c.lcsSafe && !c.lcsFormKnown && c.lcsOnWhite && c.lcsWand;
		}
		inline bool lcsInRound(const Ctx &c) {
			return c.lcsInRound;
		}
		// The run's time is not checked while the round has the bot (the round itself ends it).
		inline bool lcsTimeUp(const Ctx &c) {
			return c.performLeftMs <= 0 && !c.lcsInRound;
		}
		inline bool lcsNeedWand(const Ctx &c) {
			return !c.lcsWand && !c.lcsInRound;
		}
		// The event is over only for a bot outside the round (a round that runs is finished).
		inline bool lcsOver(const Ctx &c) {
			return !c.active && !c.lcsInRound;
		}
		// a pirate's death, the scum
		inline bool pdReady(const Ctx &c) {
			return c.pdJoined && c.pdScum >= 5;
		}
		inline bool pdReport(const Ctx &c) {
			return c.pdScum >= 5 && !c.pdJoined;
		}
		inline bool pdNeedTalk(const Ctx &c) {
			return !c.pdMark || !c.pdBag;
		}
		inline bool pdCatch(const Ctx &c) {
			return c.scumInView && c.pdBag && c.pdScum < 5;
		}
		inline bool pdRaidEmpty(const Ctx &c) {
			return !c.scumLeft && !c.scumInView && c.pdScum < 5;
		}
		inline bool pdTimeUp(const Ctx &c) {
			return c.performLeftMs <= 0 && c.pdScum < 5;
		}
		// the crew: nothing ends a journey early (nobody leaves the ship); off the ship the usual exits
		inline bool lowHpOffShip(const Ctx &c) {
			return c.hpPct < c.retreatHpPct && !c.onShip;
		}
		inline bool overOffShip(const Ctx &c) {
			return !c.active && !c.onShip;
		}
		inline bool journeyOver(const Ctx &c) {
			return c.journeyOver && !c.onShip;
		}
		inline bool onShip(const Ctx &c) {
			return c.onShip;
		}
		inline bool crewPull(const Ctx &c) {
			return c.crewReady && c.puller && c.atWork && !c.onShip;
		}
		inline bool crewTimeUp(const Ctx &c) {
			return c.performLeftMs <= 0 && !c.onShip;
		}
		inline bool crewEnter(const Ctx &c) {
			return !c.atWork && !c.onShip;
		}
		// orcsoberfest minigames / feast (#89 #87 #92 #95 #96 #104)
		inline bool laneYield(const Ctx &c) {
			return c.laneYield;
		}
		inline bool gameOn(const Ctx &c) {
			return c.gameOn;
		}
		inline bool gamePicked(const Ctx &c) {
			return c.gamePicked && !c.gameOn;
		}
		inline bool gamesDone(const Ctx &c) {
			return c.gamesDone && !c.gameOn;
		}
		// A round in progress is played out before the run's time ends it (a whack round is 30 s, a contest ~45 s,
		// a race 90 s, the feast 10 min): leaving mid-round throws the bot out with nothing.
		inline bool gameTimeUp(const Ctx &c) {
			return c.performLeftMs <= 0 && !c.gameOn;
		}
		// rise of devovorga stage 1 (#68)
		inline bool talking(const Ctx &c) {
			return c.talking;
		}
		inline bool npcNear(const Ctx &c) {
			return c.npcNear && c.atWork;
		}
	} // namespace pred

	// A Piece of Cake, stage 1: the world needs BOTH 200 substances delivered and 200 golems lured.
	// KILL role: kill the raiding Cake Golems, pick up the Sweet and Sugary Substances they drop and
	// hand them to the city's baker ("substance"); never a golem a lurer holds, never below the
	// city's lure reserve. LURE role: drag a golem onto the city's extraction machine (bot_event.cpp
	// lure machine). A city with no golem left is left for one that has some.
	inline const Strategy &cakeGolems() {
		static const Strategy s { "cake:golems",
			                      {
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "lure_busy", pred::lureBusy, Act::LURE, 92 }, // a golem on the hook is finished first
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "deliver_ready", pred::deliverReady, Act::DELIVER, 80 },
									  { "city_empty", pred::cityEmpty, Act::SWITCH_CITY, 76 },
									  { "lurer_cap", pred::surplusMove, Act::SWITCH_CITY, 75 }, // the city has its lurers: go where a slot is free
									  { "lurer_cap", pred::surplusLeave, Act::LEAVE, 74 }, // ...or end the run (no slot anywhere, or no hop left)
									  { "lure_golem", pred::lureStart, Act::LURE, 72 },
									  { "golem_in_view", pred::golem, Act::ATTACK, 70 },
									  { "corpse_with_substance", pred::corpse, Act::LOOT, 85 }, // before the next golem: the corpse is lootable for ~10 s
									  { "patrol", pred::always, Act::PATROL, 10 },
								  },
			                      { true, true, true, true } }; // stayUntilDone: golems of the raid still alive
		return s;
	}

	// A Piece of Cake, stage 2: eat the ground floor of the cake tower on Cake Keep Isle, one bite
	// per cooldown, never past the per-window cap the core enforces (read from the player's own
	// storages, so the bot and the server agree).
	inline const Strategy &cakeEat() {
		static const Strategy s { "cake:eat",
			                      {
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "bite_cap", pred::biteCap, Act::LEAVE, 95 },
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "bite_cooldown", pred::cooldown, Act::WAIT, 70 },
									  { "edible_in_reach", pred::edibleReach, Act::EAT, 60 },
									  { "edible_known", pred::edibleKnown, Act::WALK_TO_CAKE, 50 },
									  { "no_cake_left", pred::always, Act::LEAVE, 10 },
								  },
			                      { true, true, true } };
		return s;
	}

	// Halloween: find The Mutated Pumpkin west of Darashia and hit it with everyone else until it
	// dies. The server's pumpkin is NOT harmless (85 melee, area hits to 300-400, heals), hence the
	// level floor in the event table and the low_hp retreat.
	inline const Strategy &halloweenPumpkin() {
		static const Strategy s { "halloween:pumpkin",
			                      {
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "pumpkin_killed", pred::killed, Act::LEAVE, 95 },
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "pumpkin_in_view", pred::target, Act::ATTACK, 70 },
									  { "search", pred::searching, Act::SEARCH, 20 },
									  { "not_found", pred::always, Act::LEAVE, 10 },
								  },
			                      { true, true, true } };
		return s;
	}

	// Full Moon (Grimvale Mini World Change, 12th -> 15th monthly): hunt the werecreatures the full
	// moon puts on Grimvale's surface (werebadgers, wereboars), the way a player spends a full-moon
	// visit. `engaged` is reset after each kill (bot_event.cpp), so the event's end lets the bot
	// finish the creature it is fighting and then go.
	inline const Strategy &fullMoonHunt() {
		static const Strategy s { "full_moon:hunt",
			                      {
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "were_in_view", pred::target, Act::ATTACK, 70 },
									  { "patrol", pred::always, Act::PATROL, 10 },
								  },
			                      { true, false, true } };
		return s;
	}

	// A Piece of Cake, stage 3: Brutus' "mark" errand, a quest route of ten trips the way a player
	// does it (the official A Piece of Cake quest details, Rewards): step on the cake base on Cake Keep Isle,
	// take the cake mass to one city's extraction machine, back to the isle, ... until all five
	// machines are fed, then Brutus' reward dialog. The core keeps the errand per player (KV
	// `brutusErrand`, movements_cake_base_isle.lua / movements_extraction_spot.lua /
	// npc/brutus_the_baker.lua); the bot only reads it to know where to go next.
	inline const Strategy &cakeMark() {
		static const Strategy s { "cake:mark",
			                      {
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "talking", pred::markTalking, Act::MARK_TALK, 97 }, // a dialog is finished first
									  { "errand_done", pred::markDone, Act::LEAVE, 96 },
									  { "await_brutus", pred::markWaitBrutus, Act::LEAVE, 95 }, // all five fed, Brutus not there yet
									  { "claim_reward", pred::markClaim, Act::MARK_TALK, 92 },
									  { "perform_time", pred::markTimeUp, Act::LEAVE, 90 },
									  { "ask_help", pred::markHelp, Act::MARK_TALK, 85 },
									  { "step_on", pred::markStep, Act::MARK_STEP, 80 },
									  { "go_next", pred::markGo, Act::MARK_GO, 70 },
									  { "wait", pred::always, Act::WAIT, 10 },
								  },
			                      { true, true, true } };
		return s;
	}

	// Stampede (Mini World Change, Stampede Mini World Change): hunt the Terrified Elephants
	// on the strip east of Port Hope (5 kills = Trail of the Ape God). Same shape as the full moon: the
	// creature being fought is finished when the change ends; `engaged` resets after each kill.
	inline const Strategy &stampedeHunt() {
		static const Strategy s { "stampede:hunt",
			                      {
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "elephant_in_view", pred::target, Act::ATTACK, 70 },
									  { "patrol", pred::always, Act::PATROL, 10 },
								  },
			                      { true, false, true } };
		return s;
	}

	// Fury Gates (Mini World Change, Fury Gates Mini World Change / Fury Dungeon): through the
	// day's Fury Gate into the Fury Dungeon under Edron, hunt what is there, out through its archway.
	inline const Strategy &furyHunt() {
		static const Strategy s { "fury_gates:hunt",
			                      {
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "monster_in_view", pred::target, Act::ATTACK, 70 },
									  { "patrol", pred::always, Act::PATROL, 10 },
								  },
			                      { true, false, true } };
		return s;
	}

	// The Lightbearer (the official The Lightbearer quest details): fetch a magical torch from Lucius in
	// Yalahar, then travel to the basins and use the torch on each one once (the world's timer of that
	// basin goes back to 180 minutes). The core (data-global/scripts/annual_events/lightbearer/lightbearer.lua) keeps the
	// basins and each player's lit basins; the bot reads them and never writes them.
	inline const Strategy &lightbearerBasins() {
		static const Strategy s { "lightbearer:basins",
			                      {
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "talking", pred::lbTalking, Act::LB_TALK, 97 }, // a dialog is finished first
									  { "errand_done", pred::lbDone, Act::LEAVE, 96 },
									  { "perform_time", pred::lbTimeUp, Act::LEAVE, 90 },
									  { "ask_torch", pred::lbAsk, Act::LB_TALK, 85 },
									  { "light_basin", pred::lbLight, Act::LB_LIGHT, 80 },
									  { "go_next", pred::lbGo, Act::LB_GO, 70 },
									  { "wait", pred::always, Act::WAIT, 10 },
								  },
			                      { false, true, true } };
		return s;
	}

	// Christmas, the Grynch raid (Christmas, "Raids#Grynch Clan Goblin Invasion"; the server
	// christmas.lua): three waves of 25 Grynch Clan Goblins land in one city within 3 minutes. They never
	// attack and flee at once with strong haste, so the bot chases: a goblin in view first, else the
	// nearest known goblin of the city (SEARCH, any floor of the raid box), else the city's open spots. The
	// run ends when the city's raid is over (`wave_cleared`: no goblin left, no further wave due). The
	// goblin being fought is finished first (`engaged`, reset after each kill as full_moon).
	inline const Strategy &grynchRaid() {
		static const Strategy s { "grynch:raid",
			                      {
									  { "wave_cleared", pred::over, Act::LEAVE, 99 },
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "goblin_in_view", pred::target, Act::ATTACK, 70 },
									  { "goblin_known", pred::goblinKnown, Act::SEARCH, 30 },
									  { "patrol", pred::always, Act::PATROL, 10 },
								  },
			                      { true, false, true } };
		return s;
	}

	// Winterlight Solstice (Winterlight Solstice, "Percht Island"): the small boat at Svargrond's
	// harbour takes players to Percht Island while the event runs; they hunt the island's Perchts,
	// Schiachs and Baleful Bunnies (Infobox Hunt: level 80 for every vocation). The Percht Queen quest
	// (disguise, lever room, throne room) is left to players. Same shape as the full moon: the creature
	// being fought is finished when the event ends; `engaged` resets after each kill (bot_event.cpp).
	inline const Strategy &winterlightHunt() {
		static const Strategy s { "winterlight:hunt",
			                      {
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "percht_in_view", pred::target, Act::ATTACK, 70 },
									  { "patrol", pred::always, Act::PATROL, 10 },
								  },
			                      { true, false, true } };
		return s;
	}

	// Christmas, the Santa visit (Santa Claus, transcript: "hi" -> "present" -> "Here is your
	// present!"): walk to Santa Claus in a city, greet him, ask for the present. The server's npc/santa_claus.lua
	// hands one present bag per character per occurrence (player KV `christmas` / `present` = the window's
	// start); the bot only reads that claim.
	inline const Strategy &santaVisit() {
		static const Strategy s { "santa:visit",
			                      {
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "talking", pred::santaTalking, Act::SANTA_TALK, 97 }, // a dialog is finished first
									  { "present_received", pred::santaClaimed, Act::LEAVE, 96 },
									  { "perform_time", pred::santaTimeUp, Act::LEAVE, 90 },
									  { "ask_present", pred::santaNear, Act::SANTA_TALK, 85 },
									  { "find_santa", pred::always, Act::SEARCH, 20 },
								  },
			                      { false, true, true } };
		return s;
	}

	// Orcsoberfest (#85; Orcsoberfest, the official Orcsoberfest quest details, "Orcsoberfest Island"): the island
	// south-east of the Thais tent teleport. Its surface is an ordinary hunt for premium players (cows, roast
	// porks, and the bears / bandits / smugglers of the north); the crowd of Celebrating Orgers is harmless
	// and immune, the sheep are flavour. Same shape as Winterlight: the creature fought is finished first.
	inline const Strategy &orcsIslandHunt() {
		static const Strategy s { "orcs:island",
			                      {
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "prey_in_view", pred::target, Act::ATTACK, 70 },
									  { "patrol", pred::always, Act::PATROL, 10 },
								  },
			                      { true, false, true } };
		return s;
	}

	// The Great Schnitzel Hunt (#85; the official Orcsoberfest quest details, "The Great Schnitzel", "Spawn of the
	// Schnitzel", "Schnitzel Meat Grinder"): jump into the omnious cauldron near one of 17 towns; in the lair,
	// kill the Spawns of the Schnitzel (they never hit back), take the meat grinder a young one leaves, use it on
	// The Great Schnitzel from any distance in sight: one Schnitzel Point per grinder, 50 at most. Attacking the
	// Great Schnitzel itself only gets you drunk, so it is never a target. A grinder in hand is used first.
	inline const Strategy &orcsSchnitzel() {
		static const Strategy s { "orcs:schnitzel",
			                      {
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "points_full", pred::pointsFull, Act::LEAVE, 96 },
									  { "grind", pred::grind, Act::GRIND, 95 },
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "grinder_known", pred::grinderKnown, Act::PICKUP, 80 },
									  { "spawn_in_view", pred::target, Act::ATTACK, 70 },
									  { "wait", pred::always, Act::PATROL, 10 },
								  },
			                      { true, true, true } };
		return s;
	}

	// The Feeding Grounds and Do not Feed the Porker (#85; the official Orcsoberfest quest details: 10 Schnitzel
	// Points open the cave for 2 hours; its Orgers drop the porker's food, which players carry to the sty and
	// use on the porker; 300 items in all, then everyone who fed it slaughters the Fat Porker). Hunt the
	// Orgers, take the food they drop, carry it out to the sty before it rots (3 minutes) and feed it; back
	// into the cave while time is left. The Fat Porker (no attacks) is a target for those who fed it.
	inline const Strategy &orcsFeeding() {
		static const Strategy s { "orcs:feeding",
			                      {
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "feed_due", pred::feedDue, Act::FEED, 92 },
									  { "perform_time", pred::feedTimeUp, Act::LEAVE, 90 },
									  { "food_known", pred::foodKnown, Act::PICKUP, 75 },
									  { "orger_in_view", pred::targetAtWork, Act::ATTACK, 70 },
									  { "to_the_cave", pred::notAtWork, Act::ENTER, 40 },
									  { "patrol", pred::always, Act::PATROL, 10 },
								  },
			                      { true, false, true } };
		return s;
	}

	// Rise of Devovorga (#68; the official Rise of Devovorga quest details): after the rumble the five surface portals
	// lead into the incarnations' lairs, each for a level range (soul 20-40, fury 40-80, dark knowledge 40-160,
	// power 160+, hatred 160+). Fight the incarnation; it rises again 5 minutes after its death, so the bot
	// waits by its spawn. Stage 2 ends when all five are dead at once (then the portals lead nowhere).
	inline const Strategy &devoIncarnation() {
		static const Strategy s { "devo:incarnation",
			                      {
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "incarnation_in_view", pred::target, Act::ATTACK, 70 },
									  { "wait_respawn", pred::always, Act::PATROL, 10 },
								  },
			                      { true, false, true } };
		return s;
	}

	// Rise of Devovorga, the reward (#68): a character that contributed to an incarnation's or Devovorga's
	// death passes any portal into the reward room while the world reward runs, and opens each chest once
	// (level-gated). The core keeps both in the player KV; the bot only reads them.
	inline const Strategy &devoReward() {
		static const Strategy s { "devo:reward",
			                      {
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "reward_taken", pred::workDone, Act::LEAVE, 96 },
									  { "open_chest", pred::chestDue, Act::OPEN_CHEST, 85 },
									  { "perform_time", pred::errandTimeUp, Act::LEAVE, 80 },
									  { "wait", pred::always, Act::WAIT, 10 },
								  },
			                      { false, true, true } };
		return s;
	}

	// DISABLED (owner, 2026-12-16: the event's map): no eventTable row, no engine half; kept for when it comes back.
	// Nimmersatt's Lair (Nimmersatt's Lair, "Rascalio"; the core: data-global/scripts/annual_events/
	// nimmersatt/nimmersatt.lua): Rascalio rows premium characters from the coast north of Carlin to Banor's Eye, the hole in the
	// frozen lake leads into the cave; a snowball from a snow heap (one at a time, it melts in 60 s) is "used with"
	// the Lava Wall from 6 tiles in sight (100 damage). A snowball in hand is thrown first; the brides are passive
	// (fear, drunkenness, root; the red one burns the snowball): the bot carries on through them, as players do.
	inline const Strategy &nimHeist() {
		static const Strategy s { "nim:heist",
			                      {
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "talking", pred::npcTalking, Act::TALK, 97 },
									  { "throw", pred::nimThrow, Act::THROW, 95 },
									  { "perform_time", pred::nimTimeUp, Act::LEAVE, 90 },
									  { "to_the_cave", pred::notAtWorkIdle, Act::ENTER, 80 },
									  { "carry", pred::nimCarry, Act::CARRY, 70 },
									  { "fetch", pred::nimFetch, Act::FETCH, 60 },
									  { "wait", pred::always, Act::WAIT, 10 },
								  },
			                      { true, true, true } };
		return s;
	}

	// Last Creep Standing (#68; Last Creep Standing, "Casper"; the core:
	// last_creep_standing.lua): Casper hands out the Shapechanger ("change"); whoever stands on his carpet when the
	// round starts is on Kurik's stage. Each cycle: the wand on the white floor turns you into a creature, its
	// teleporter takes you to a side room (a wrong one pushes you back); too slow = out. Eight cycles = the round won.
	inline const Strategy &lcsRound() {
		static const Strategy s { "lcs:round",
			                      {
									  { "event_over", pred::lcsOver, Act::LEAVE, 99 },
									  { "talking", pred::npcTalking, Act::TALK, 97 },
									  { "round_over", pred::lcsDone, Act::LEAVE, 96 },
									  { "gate", pred::lcsGate, Act::GATE, 94 },
									  { "use_wand", pred::lcsUseWand, Act::USE_WAND, 93 },
									  { "in_round", pred::lcsInRound, Act::WAIT, 92 },
									  { "perform_time", pred::lcsTimeUp, Act::LEAVE, 90 },
									  { "get_wand", pred::lcsNeedWand, Act::TALK, 80 },
									  { "wait_carpet", pred::always, Act::WAIT, 10 },
								  },
			                      { true, true, true } };
		return s;
	}
	// Orcsoberfest, the island's minigames (#89 Hammerschlagen, #87 bass fishing, #92 Whack the Orc, #95 the Sausage
	// Eating Contest, #96 the Great Food Race; the official Orcsoberfest quest details): one game after another while the run
	// lasts, each as a player plays it (the core's levers, casks, beams, rods, hammer, plates and fork). Single lanes
	// (one whack game, one contest, one race at a time) are taken only when no real player waits for or uses them,
	// and handed back at once when one turns up (`yield`, owner rule). A round in progress is played out.
	inline const Strategy &orcsGames() {
		static const Strategy s { "orcs:games",
			                      {
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "yield", pred::laneYield, Act::YIELD, 98 },
									  { "in_round", pred::gameOn, Act::PLAY, 95 },
									  { "perform_time", pred::gameTimeUp, Act::LEAVE, 90 },
									  { "games_done", pred::gamesDone, Act::LEAVE, 85 },
									  { "to_game", pred::gamePicked, Act::PLAY, 50 },
									  { "pick_game", pred::always, Act::SEARCH, 20 },
								  },
			                      { false, true, true } };
		return s;
	}

	// Orcsoberfest, King Chuck's feast (#104; the official Orcsoberfest quest details "The Feast"): 1-5 players pull the lever
	// in the lever room (reached by the Feeding Grounds' west teleport on the second floor), then 10 minutes of stew
	// (the cook's wish from the heaps into the cauldron), beer elementals (armed traps, captured beers herded to the
	// north-west casks) and the angry king (the barrel's beer in his way), twice, then the Orger Treasure. Bots feast
	// only when no real player is in the lever room or the arena; one turning up there ends the bots' feast (`yield`).
	inline const Strategy &orcsFeast() {
		static const Strategy s { "orcs:feast",
			                      {
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "yield", pred::laneYield, Act::YIELD, 98 },
									  { "feast_done", pred::workDone, Act::LEAVE, 96 },
									  { "feasting", pred::gameOn, Act::PLAY, 95 },
									  { "perform_time", pred::gameTimeUp, Act::LEAVE, 90 },
									  { "to_lobby", pred::notAtWork, Act::ENTER, 40 },
									  { "lobby", pred::always, Act::PLAY, 20 },
								  },
			                      { true, true, true } };
		return s;
	}

	// DISABLED (owner, 2026-12-16: the event's map): no eventTable row, no engine half (pdScum, pdCrew, pd::).
	// A Pirate's Death to Me, the scum (#68; the official A Pirate's Death to Me quest details, the official Smaralda dialogue; the
	// core: pirates_death.lua): Smaralda reveals the soul mark ("soul seeing", yes, yes) and hands out the Scum Bag
	// ("join", yes); the bag "used" on a Spectral Scum of the town raid catches it; five caught and "join" again: the
	// crystal ball takes you to the Ghost Captain (the crew stage).
	inline const Strategy &pdScum() {
		static const Strategy s { "pd:scum",
			                      {
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "talking", pred::npcTalking, Act::TALK, 97 },
									  { "ready", pred::pdReady, Act::LEAVE, 96 },
									  { "report", pred::pdReport, Act::TALK, 92 },
									  { "perform_time", pred::pdTimeUp, Act::LEAVE, 90 },
									  { "mark_and_bag", pred::pdNeedTalk, Act::TALK, 85 },
									  { "catch", pred::pdCatch, Act::CATCH, 70 },
									  { "raid_empty", pred::pdRaidEmpty, Act::LEAVE, 60 },
									  { "search", pred::always, Act::SEARCH, 10 },
								  },
			                      { true, true, true } };
		return s;
	}

	// A Pirate's Death to Me, the crew (#68): four of one soul mark on the glowing switches, one pulls the lever; 2
	// minutes to reach the decks, a 5-minute journey (bats shot with the telescopes, the spark led to the core, the
	// purple flame fed with the right charge, rats dusted and cracks mended). Nothing ends a journey early: a bot
	// on the ship stays on its deck until the captain sends the crew back to the cave.
	inline const Strategy &pdCrew() {
		static const Strategy s { "pd:crew",
			                      {
									  { "low_hp", pred::lowHpOffShip, Act::RETREAT, 100 },
									  { "event_over", pred::overOffShip, Act::LEAVE, 99 },
									  { "journey_over", pred::journeyOver, Act::LEAVE, 98 },
									  { "deck_job", pred::onShip, Act::DECK_JOB, 95 },
									  { "pull", pred::crewPull, Act::PULL, 92 },
									  { "perform_time", pred::crewTimeUp, Act::LEAVE, 90 },
									  { "to_the_cave", pred::crewEnter, Act::ENTER, 40 },
									  { "wait_crew", pred::always, Act::WAIT, 10 },
								  },
			                      { true, true, true } };
		return s;
	}

	namespace nim {
		inline constexpr int32_t THROW_RANGE = 6; // nimmersatt.lua THROW_RANGE (the snowball's range, sight needed)
		inline constexpr int64_t SNOWBALL_LIFE_MS = 60000; // it melts in the backpack
		// A throw lands: same floor, within range, clear sight (the core checks the same three).
		inline bool throwOk(int32_t dz, int32_t dist, bool sight) {
			return dz == 0 && dist <= THROW_RANGE && sight;
		}
	} // namespace nim

	namespace lcs {
		// The eight forms in compass order (last_creep_standing.lua DIRS / FORM): N Carniphila .. NW Pharaoh.
		inline constexpr const char* DIRS[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
		inline constexpr uint16_t FORM_LOOK[8] = { 120, 47, 232, 246, 305, 311, 320, 89 };
		// The direction a form outfit stands for; -1 = not one of the eight.
		inline int32_t dirOfLook(uint16_t look) {
			for (int32_t i = 0; i < 8; ++i) {
				if (FORM_LOOK[i] == look) {
					return i;
				}
			}
			return -1;
		}
		inline constexpr int64_t ANNOUNCE_S = 15 * 60; // the round is announced 15 minutes before it starts
		// Join while the round is announced and there is time to get onto the carpet: from the announcement to
		// `leadS` seconds before the start (the trip from a temple; the planner walk Darashia -> carpet is 250 tiles).
		inline bool joinWindow(int64_t now, int64_t nextTs, int64_t leadS) {
			return nextTs > 0 && now >= nextTs - ANNOUNCE_S && now < nextTs - leadS;
		}
		// Bots per round at most: the stage's eight teleporters and the 3x3 white floor are a player's challenge;
		// six bots leave the gates free for the players (own default; the core enforces the same number).
		inline constexpr int32_t ROUND_BOT_CAP = 6;
		// The wand after the teleport onto the white floor: a player's reaction, 0.4-1.2 s (own default; the cycle is
		// 10-17 s, the farthest teleporter 16 steps from the white floor, botnavsim stage matrix).
		inline constexpr int32_t REACT_MIN_MS = 400, REACT_MAX_MS = 1200;
	} // namespace lcs

	namespace pd {
		inline constexpr int32_t SCUM_NEEDED = 5;
		// Scum a raid town keeps for players: bots catch only while more than this many are alive there (own
		// default; 8 per town and raid, pirates_death.lua RAID_PER_TOWN).
		inline constexpr int32_t PLAYER_RESERVE = 3;
		inline bool botMayCatch(int32_t townLive) {
			return townLive > PLAYER_RESERVE;
		}
		inline constexpr const char* MARKS[5] = { "arrow", "rock", "rope", "rune", "torch" };
		inline int32_t markIndex(const std::string &m) {
			for (int32_t i = 0; i < 5; ++i) {
				if (m == MARKS[i]) {
					return i;
				}
			}
			return -1;
		}
		// The elemental charge's outfit (pirates_death.lua ELEM) -> the shrine that takes it: 0 fire, 1 energy, 2 earth.
		inline int32_t shrineOfLook(uint16_t look) {
			return look == 49 ? 0 : (look == 293 ? 1 : (look == 301 ? 2 : -1));
		}
		// The crew's deck jobs, one per switch: the bats (telescopes, upper deck), the core (the spark, upper deck),
		// the flame (charges, middle deck), the rats (duster + kit, lower deck).
		enum class Job : uint8_t { BATS,
			                       CORE,
			                       FLAME,
			                       RATS };
		inline const char* jobName(Job j) {
			static const char* n[] = { "bats", "core", "flame", "rats" };
			return n[static_cast<uint8_t>(j)];
		}
		inline Job jobOfSwitch(int32_t idx) {
			return static_cast<Job>(std::clamp(idx, 0, 3));
		}
		inline constexpr int32_t CREW = 4;
		// The mark a new crew forms around: the one with the most bots ready for it (ties: the lowest index); -1 = none
		// has a full crew's worth. `ready` counts bots per mark that joined Smaralda's crew this occurrence.
		inline int32_t formingMark(const int32_t* ready) {
			int32_t best = -1;
			for (int32_t i = 0; i < 5; ++i) {
				if (ready[i] >= CREW && (best < 0 || ready[i] > ready[best])) {
					best = i;
				}
			}
			return best;
		}
	} // namespace pd
	// Rise of Devovorga, stage 1 (#68; the official Rise of Devovorga quest details: talk to A Beautiful Girl "an uncertain
	// amount of times with uncertain intervals" to wake Devovorga): through the Vengoth energy gate into the lair, greet
	// her (hi .. bye) once, and leave. The core counts a greeting only 60 s after the last one (devovorga.lua).
	inline const Strategy &devoGirl() {
		static const Strategy s { "devo:girl",
			                      {
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "talking", pred::talking, Act::GREET, 97 },
									  { "greeted", pred::workDone, Act::LEAVE, 96 },
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "greet", pred::npcNear, Act::GREET, 85 },
									  { "to_lair", pred::notAtWork, Act::ENTER, 40 },
									  { "find_girl", pred::always, Act::SEARCH, 20 },
								  },
			                      { false, true, true } };
		return s;
	}

	// Rise of Devovorga, stage 3 in the lair (#68; the official Rise of Devovorga quest details, "Bloom of Doom", "Spawn of
	// Devovorga", "Vulnerable Cocoon", "Devovorga"): the Blooms of Doom (immobile, 9600-9900 melee), the Spawns they
	// leave, the Vulnerable Cocoon, then Devovorga (a radius-6 earth hit to 4000). Each foe has its own rule for who may
	// fight it and from how far (botevent::devo::lairRule); the incarnation phase in between is devo_incarnation's.
	inline const Strategy &devoLair() {
		static const Strategy s { "devo:lair",
			                      {
									  { "low_hp", pred::lowHp, Act::RETREAT, 100 },
									  { "event_over", pred::over, Act::LEAVE, 99 },
									  { "perform_time", pred::timeUp, Act::LEAVE, 90 },
									  { "foe_in_view", pred::targetAtWork, Act::ATTACK, 70 },
									  { "to_lair", pred::notAtWork, Act::ENTER, 40 },
									  { "wait", pred::always, Act::PATROL, 10 },
								  },
			                      { true, false, true } };
		return s;
	}

	namespace orcs {
		// Island prey (lower-case, island-monster.xml): never a Celebrating Orger (immune, the crowd) or a sheep.
		inline bool isIslandPrey(const std::string &n) {
			return n == "cow" || n == "roast pork" || n == "bear" || n == "bandit" || n == "smuggler";
		}
		inline bool isOrger(const std::string &n) {
			return n == "orger" || n == "loricate orger" || n == "bellicose orger";
		}
		// The porker's food (orcsoberfest_porker.lua FOODS): addled egg .. potato peelings.
		inline bool isFood(uint16_t id) {
			return id >= 32026 && id <= 32031;
		}
		inline constexpr int32_t MAX_POINTS = 50; // Schnitzel Points (orcsoberfest_schnitzel.lua SZ.maxPoints)
		inline constexpr int32_t FEEDING_COST = 10; // the Feeding Grounds' price in Schnitzel Points (FG.cost)
		// Feed now: enough food held, or the oldest piece is getting stale (it vanishes 180 s after it appeared,
		// the walk from the cave to the sty is ~60 tiles), or the run is over.
		inline bool feedDue(int32_t held, int64_t oldestHeldMs, int64_t performLeftMs, int32_t want = 5, int64_t staleMs = 60000) {
			return held > 0 && (held >= want || oldestHeldMs >= staleMs || performLeftMs <= 0);
		}
		// Join: the cave takes 10 Schnitzel Points, or the time left of an earlier visit.
		inline bool feedingAffordable(int32_t points, int64_t accessLeftSec) {
			return points >= FEEDING_COST || accessLeftSec > 60;
		}
	} // namespace orcs

	namespace devo {
		// The five incarnations (devovorga.lua INC): portal level ranges (maxLevel 0 = none).
		struct Incarnation {
			const char* key;
			const char* boss; // lower case
			int32_t minLevel, maxLevel;
		};
		inline constexpr Incarnation INC[5] = {
			{ "soul", "anmothra", 20, 40 },
			{ "fury", "irahsae", 40, 80 },
			{ "knowledge", "teneshpar", 40, 160 },
			{ "power", "chikhaton", 160, 0 },
			{ "hatred", "phrodomo", 160, 0 },
		};
		inline bool fits(int32_t i, int32_t level) {
			if (i < 0 || i >= 5) {
				return false;
			}
			return level >= INC[i].minLevel && (INC[i].maxLevel == 0 || level <= INC[i].maxLevel);
		}
		// The incarnations' world state (KV devovorga/world): portals lead into the lairs after the rumble of
		// stage 2 until the five are down together, and again in stage 3's "incarn" phase.
		inline bool portalsOpen(int32_t stage, bool rumbled, bool s2done, const std::string &sub, int32_t result) {
			return result == 0 && ((stage == 2 && rumbled && !s2done) || (stage == 3 && sub == "incarn"));
		}
		struct PortalIn {
			bool reachable = false; // bots have a way there (a planner walk or an authored leg)
			bool alive = false; // its incarnation is up now
			int32_t etaSec = 0;
			int32_t crowd = 0; // event bots already there or on the way
		};
		// Bots per lair at most: the lairs are small rooms behind one gate; 15 bots in Phrodomo's lair blocked
		// its only corridor, so a third of them could not walk back to the gate (#68 arm 1: exit_stuck 9 of 50).
		inline constexpr int32_t LAIR_CAP = 8;
		// The portal a bot of `level` goes to: one in its level range with a way there and room in the lair;
		// a live incarnation first, then the trip plus 30 s per bot already there. -1 = none fits (the LEVEL
		// verdict, or every fitting lair full).
		inline int32_t pickPortal(const PortalIn* p, int32_t level) {
			int32_t best = -1;
			int64_t bestScore = INT64_MAX;
			for (int32_t i = 0; i < 5; ++i) {
				if (!p[i].reachable || !fits(i, level) || p[i].crowd >= LAIR_CAP) {
					continue;
				}
				const int64_t sc = static_cast<int64_t>(p[i].etaSec) + 30LL * p[i].crowd + (p[i].alive ? 0 : 300);
				if (sc < bestScore) {
					bestScore = sc;
					best = i;
				}
			}
			return best;
		}

		// ---- stage 1: the girl (devovorga.lua D.onGirlGreet: WAKE_TALKS greetings at least WAKE_GAP_S apart) ----
		inline bool girlAwake(int32_t stage, int32_t result) {
			return stage == 1 && result == 0;
		}

		// ---- stage 3 in the lair (devovorga.lua w.sub): the chamber holds a fight in these phases; "incarn" is the
		// portals' (devo_incarnation), "won" / "" none.
		inline bool lairOpen(int32_t stage, const std::string &sub, int32_t result) {
			return stage == 3 && result == 0 && (sub == "blooms" || sub == "spawns" || sub == "cocoonWait" || sub == "cocoon" || sub == "devovorga");
		}
		enum class LairFoe : uint8_t { NONE, BLOOM, SPAWN, VCOCOON, DEVOVORGA };
		inline LairFoe lairFoe(const std::string &lowerName) {
			if (lowerName == "bloom of doom") {
				return LairFoe::BLOOM;
			}
			if (lowerName == "spawn of devovorga") {
				return LairFoe::SPAWN;
			}
			if (lowerName == "vulnerable cocoon") {
				return LairFoe::VCOCOON;
			}
			if (lowerName == "devovorga") {
				return LairFoe::DEVOVORGA;
			}
			return LairFoe::NONE; // the immune Cocoon, Devovorga (Invincible), the incarnations (their lairs' run)
		}
		inline const char* lairFoeName(LairFoe f) {
			static const char* n[] = { "none", "bloom", "spawn", "vcocoon", "devovorga" };
			return n[static_cast<uint8_t>(f)];
		}
		// Devovorga's melee (3000) and her radius-6 earth hit (4000) can land in the same second (devovorga.lua
		// monster file, Devovorga): a melee fighter needs this much health to stand next to her.
		inline constexpr int32_t MELEE_DEVO_MIN_HP = 7000;
		inline constexpr int32_t DEVO_AREA_RADIUS = 6;
		struct LairRule {
			bool may = false;
			int32_t minDist = 0; // the closest the bot stands (0 = the vocation's own chase / kite)
		};
		// Who fights what (own defaults from the monster files; the official data gives no tactic):
		// - a Bloom of Doom hits 9600-9900 from next to it and never moves: ranged vocations only, never closer than 2;
		// - a Spawn of Devovorga (melee 400): anyone, but a melee fighter not one standing within 2 of a bloom;
		// - the Vulnerable Cocoon (melee 500, radius-4 stones 350): anyone;
		// - Devovorga: ranged from just outside her radius-6 hit (7); melee only with MELEE_DEVO_MIN_HP.
		inline LairRule lairRule(LairFoe f, bool ranged, int32_t maxHp, bool nearBloom) {
			switch (f) {
				case LairFoe::BLOOM:
					return { ranged, 2 };
				case LairFoe::SPAWN:
					return { ranged || !nearBloom, 0 };
				case LairFoe::VCOCOON:
					return { ranged || !nearBloom, 0 };
				case LairFoe::DEVOVORGA:
					return ranged ? LairRule { true, DEVO_AREA_RADIUS + 1 } : LairRule { maxHp >= MELEE_DEVO_MIN_HP, 0 };
				default:
					return {};
			}
		}
		// Which foe first: the cocoon (it ends the phase), then the spawns (they hunt the crowd), then blooms, then her.
		inline int32_t lairFoeRank(LairFoe f) {
			switch (f) {
				case LairFoe::VCOCOON:
					return 4;
				case LairFoe::SPAWN:
					return 3;
				case LairFoe::BLOOM:
					return 2;
				case LairFoe::DEVOVORGA:
					return 1;
				default:
					return 0;
			}
		}
		// Where a ranged bot stands off a foe: `dist` tiles from it on the bot's side (Chebyshev, the straight-line
		// direction from the foe through the bot; the bot's own tile when it stands right on the foe's tile).
		inline Pt standOff(Pt foe, Pt bot, int32_t dist) {
			int32_t dx = bot.x - foe.x, dy = bot.y - foe.y;
			if (dx == 0 && dy == 0) {
				dx = 1;
			}
			const int32_t m = std::max(std::abs(dx), std::abs(dy));
			return { foe.x + (dx * dist + (dx >= 0 ? m / 2 : -m / 2)) / m, foe.y + (dy * dist + (dy >= 0 ? m / 2 : -m / 2)) / m, foe.z };
		}

		// The reward rooms (devovorga.lua REWARD_CHESTS; README "Reward rooms", #68 routes). Four rooms in a chain:
		// A (the landing, the statue) -> Bn (the stone of insight) -> Bs (the level 20 backpack) -> C (the level 40
		// and 70 backpacks). A<->Bn and Bn<->Bs are joined by map teleports with no destination (a player walks over
		// them), Bs -> C by the scripted energy gate (level 40+, one way). C has its own exit.
		enum Room : int8_t { ROOM_NONE = -1, ROOM_A = 0, ROOM_BN = 1, ROOM_BS = 2, ROOM_C = 3 };
		inline constexpr int32_t CHESTS = 5;
		struct RewardChest {
			const char* key; // KV `chest-<key>` (devovorga.lua claimChest)
			int32_t level;
			Room room;
		};
		inline constexpr RewardChest CHEST[CHESTS] = {
			{ "statue", 20, ROOM_A }, { "insight", 20, ROOM_BN }, { "bp20", 20, ROOM_BS }, { "bp40", 40, ROOM_C }, { "bp70", 70, ROOM_C },
		};
		inline constexpr int32_t CHEST_TRIES = 3;
		// The next chest to open: chain order, the level allows it, not claimed (bit i of claimedMask), fewer
		// than CHEST_TRIES uses, and never one behind the bot once it is in room C (the gate is one way). -1 = none.
		inline int32_t nextChest(int32_t level, uint32_t claimedMask, const int32_t* tries, int32_t room) {
			for (int32_t i = 0; i < CHESTS; ++i) {
				if (level < CHEST[i].level || (claimedMask & (1u << i)) != 0 || tries[i] >= CHEST_TRIES) {
					continue;
				}
				if (room == ROOM_C && CHEST[i].room != ROOM_C) {
					continue;
				}
				return i;
			}
			return -1;
		}
		// The room next on the way from `from` to `to`: +1 / -1 along the chain (C is only entered, never left
		// backwards). ROOM_NONE = already there, or no way.
		inline int32_t nextRoom(int32_t from, int32_t to) {
			if (from < ROOM_A || to < ROOM_A || from == to || from == ROOM_C) {
				return ROOM_NONE;
			}
			return from < to ? from + 1 : from - 1;
		}
		// The room a bot leaves from: A, Bs and C have an exit; Bn goes back to A first.
		inline int32_t exitRoom(int32_t room) {
			return room == ROOM_BN ? ROOM_A : room;
		}
	} // namespace devo

	// ---- Orcsoberfest: the island's minigames (#89 #87 #92 #95 #96) ------------------------------
	namespace orcsgames {
		enum class Game : uint8_t { HAMMER = 0, WHACK, SAUSAGE, RACE, FISHING, COUNT };
		inline constexpr size_t GAMES = static_cast<size_t>(Game::COUNT);
		inline const char* gameName(Game g) {
			static const char* n[] = { "hammer", "whack", "sausage", "race", "fishing", "none" };
			return n[std::min<size_t>(static_cast<size_t>(g), GAMES)];
		}
		// One game's state for this bot (the core's own cooldowns in the player KV; the lane's people by scan).
		struct GameIn {
			bool open = true; // the game's things are on the map (casks + beams, the lever, the rods ...)
			int64_t cooldownSec = 0; // this bot's own cooldown there (hammer 30 min, whack 15, sausage 15, race 30)
			bool realWants = false; // a real player is in the lane's room / round, or by its entry teleport
			bool running = false; // a round of someone else's is on (whack / contest / race): the queue would wait
			int32_t botsWaiting = 0; // other event bots already waiting in its queue room (the contest needs 3)
			bool needBait = false; // fishing: no worm in the backpack and none to be bought
			int32_t tries = 0; // games of this kind this run (each kind is played once per run, fishing up to 2 rounds)
		};
		// Base weights, own default (the official data ranks none): the point games first, the contest when others wait for it,
		// fishing as the filler a player does between games.
		inline int32_t gameWeight(Game g, const GameIn &in) {
			switch (g) {
				case Game::HAMMER:
					return 30;
				case Game::WHACK:
					return 30;
				case Game::RACE:
					return 25;
				case Game::SAUSAGE:
					return in.botsWaiting > 0 ? 60 : 15;
				case Game::FISHING:
					return 10;
				default:
					return 0;
			}
		}
		inline bool playable(Game g, const GameIn &in) {
			if (!in.open || in.cooldownSec > 0 || in.realWants || in.needBait) {
				return false;
			}
			if (g == Game::FISHING) {
				return in.tries < 2;
			}
			return in.tries < 1 && !(in.running && g != Game::SAUSAGE);
		}
		// The next game: a weighted pick among the playable ones; COUNT = nothing left (the run leaves `games_done`).
		inline Game pickGame(const std::array<GameIn, GAMES> &in, uint32_t rnd) {
			int32_t total = 0;
			for (size_t i = 0; i < GAMES; ++i) {
				if (playable(static_cast<Game>(i), in[i])) {
					total += gameWeight(static_cast<Game>(i), in[i]);
				}
			}
			if (total <= 0) {
				return Game::COUNT;
			}
			int32_t r = static_cast<int32_t>(rnd % static_cast<uint32_t>(total));
			for (size_t i = 0; i < GAMES; ++i) {
				if (!playable(static_cast<Game>(i), in[i])) {
					continue;
				}
				r -= gameWeight(static_cast<Game>(i), in[i]);
				if (r < 0) {
					return static_cast<Game>(i);
				}
			}
			return Game::COUNT;
		}
		// The owner's lane rule: a bot never takes a single lane a real player waits for or uses, and hands it back
		// when one turns up, unless the round with the bot in it is already running and the real player is not in it
		// (it ends within the round's own time: whack 30 s, contest ~45 s, race 90 s). The feast is longer (10 min),
		// so for it `roundShort` is false and the bots leave the round too.
		inline bool mustYield(bool realWants, bool inRound, bool roundShort) {
			return realWants && !(inRound && roundShort);
		}
		// The contest needs 3 players in the room (orcsoberfest_sausage.lua SC.minPlayers): the bot with the lowest
		// guid among the ready bots pulls, never with a real player in the room (that player's contest, not ours).
		inline bool sausagePull(int32_t readyBots, int32_t realInRoom, bool lowestReady, int32_t minPlayers = 3) {
			return realInRoom == 0 && readyBots >= minPlayers && lowestReady;
		}
		inline constexpr int64_t SAUSAGE_WAIT_MS = 120000; // a bot waits this long in the room for two more (own default)
		// Whack the Orc: the next head to hit: the nearest orc (32041), never a cat (32040: disqualified).
		struct Head {
			Pt p;
			bool cat = false;
		};
		inline int32_t whackPick(const std::vector<Head> &heads, Pt bot) {
			int32_t best = -1, bestD = INT32_MAX;
			for (size_t i = 0; i < heads.size(); ++i) {
				if (heads[i].cat || heads[i].p.z != bot.z) {
					continue;
				}
				const int32_t d = cheb(heads[i].p, bot);
				if (d < bestD) {
					bestD = d;
					best = static_cast<int32_t>(i);
				}
			}
			return best;
		}
		// Hammerschlagen: 3 sips within 20 s make you Superdrunk for 20 s (orcsoberfest_hammer.lua H); then a beam.
		enum class HammerStep : uint8_t { SIP, NAIL, DONE };
		inline HammerStep hammerNext(bool superdrunk, int32_t nailed, int32_t rounds = 3) {
			if (nailed >= rounds) {
				return HammerStep::DONE;
			}
			return superdrunk ? HammerStep::NAIL : HammerStep::SIP;
		}
		// The Great Food Race: the fork on the wagon when it is slowed (a slime or a dog: the fork's meat ends it) and
		// not used already (10 s); the finish line is x >= 33851 (orcsoberfest_race.lua RC.finishX).
		inline bool raceFork(bool forkHeld, bool wagonUsed, bool wagonSlowed) {
			return forkHeld && !wagonUsed && wagonSlowed;
		}
	} // namespace orcsgames

	// ---- Orcsoberfest: King Chuck's feast (#104) -------------------------------------------------
	namespace feast {
		enum class Kind : uint8_t { NONE, STEW, BEER, CHUCK, TREASURE };
		inline Kind kindFrom(const std::string &s) {
			if (s == "stew") {
				return Kind::STEW;
			}
			if (s == "beer") {
				return Kind::BEER;
			}
			if (s == "chuck") {
				return Kind::CHUCK;
			}
			if (s == "treasure") {
				return Kind::TREASURE;
			}
			return Kind::NONE;
		}
		inline const char* kindName(Kind k) {
			static const char* n[] = { "none", "stew", "beer", "chuck", "treasure" };
			return n[static_cast<uint8_t>(k)];
		}
		inline constexpr int32_t MAX_PLAYERS = 5; // orcsoberfest_feast.lua FT.maxPlayers
		inline constexpr int64_t TEAM_WAIT_MS = 60000; // the first bot in the lever room waits this long for more (own default)
		// the official Orcsoberfest quest details: "a minimum of 3 is recommended to complete the Feast successfully": a team
		// of 3 goes after TEAM_WAIT_MS, a smaller one only after TEAM_SMALL_WAIT_MS (own default; arms a1-a4 pulled
		// alone or in pairs after 60 s and four elementals chased one or two bots)
		inline constexpr int32_t TEAM_MIN = 3;
		inline constexpr int64_t TEAM_SMALL_WAIT_MS = 180000;
		// The lever: never while a feast runs or a real player is in the lever room / the arena; the bots in the room
		// that may feast (no cooldown) pull as a team once it is full, or 3+ after TEAM_WAIT_MS, or any after
		// TEAM_SMALL_WAIT_MS; the lowest guid pulls.
		inline bool mayPull(bool running, int32_t realThere, int32_t readyBots, int64_t waitedMs, bool lowestReady) {
			return !running && realThere == 0 && readyBots >= 1 && lowestReady
				&& (readyBots >= MAX_PLAYERS || (readyBots >= TEAM_MIN && waitedMs >= TEAM_WAIT_MS) || waitedMs >= TEAM_SMALL_WAIT_MS);
		}
		// Stew: one bot fetches each wish (the lowest guid of the team), the others keep clear of the heaps.
		inline bool fetcher(uint32_t me, const std::vector<uint32_t> &team) {
			uint32_t lo = me;
			for (const auto g : team) {
				lo = std::min(lo, g);
			}
			return lo == me;
		}
		// Where to stand so a creature at `c` moves onto `goal`: `dist` tiles from `c`, on the far side from `goal`
		// (a captured beer flees from players: from behind it drives it toward the casks); `toward` = the reverse (a
		// chaser comes at you: stand beyond the trap / the beer so its walk passes over it).
		inline Pt behind(Pt c, Pt goal, int32_t dist) {
			int32_t dx = c.x - goal.x, dy = c.y - goal.y;
			if (dx == 0 && dy == 0) {
				dx = 1;
			}
			const int32_t m = std::max(std::abs(dx), std::abs(dy));
			return { c.x + (dx * dist + (dx >= 0 ? m / 2 : -m / 2)) / m, c.y + (dy * dist + (dy >= 0 ? m / 2 : -m / 2)) / m, c.z };
		}
		inline Pt beyond(Pt chaser, Pt over, int32_t dist) {
			return behind(over, chaser, dist);
		}

		// ---- The chasers' stages (beer elementals, the angry king): step-by-step kiting (#feast-wins) ----
		// The core (orcsoberfest_feast.lua) hits a participant who stands NEXT TO an elemental / the angry king every 2 s
		// (3 elemental hits = 60 s off the feast, 3 king hits = thrown out). Walking costs: an orthogonal step 1, a
		// diagonal step 3 (creature.hpp WALK_DIAGONAL_EXTRA_COST), for the chasers too, so a chaser closes in on the
		// Manhattan metric and a bot that flees diagonally loses 2 steps (arm a1-a4: the old 7x7 "farthest tile" dodge
		// picked diagonals and still took 24 hits a feast). The elementals (speed 190) are as fast as a level-81 character.
		inline constexpr int32_t DIAG_COST = 3;
		// The arena's static walkable tiles (no wall, counter, cauldron or the exit teleport); creatures are not in it.
		struct Grid {
			int32_t x0 = 0, y0 = 0, w = 0, h = 0, z = 0;
			std::vector<uint8_t> cell; // 1 = walkable
			bool in(int32_t x, int32_t y) const {
				return x >= x0 && y >= y0 && x < x0 + w && y < y0 + h;
			}
			bool walk(int32_t x, int32_t y) const {
				return in(x, y) && cell[static_cast<size_t>((y - y0) * w + (x - x0))] != 0;
			}
			size_t idx(int32_t x, int32_t y) const {
				return static_cast<size_t>((y - y0) * w + (x - x0));
			}
		};
		// Orthogonal steps a chaser at `c` still needs to stand next to `p` (0 = next to it: it hits).
		inline int32_t reach(Pt c, Pt p) {
			return std::max(std::abs(c.x - p.x) - 1, 0) + std::max(std::abs(c.y - p.y) - 1, 0);
		}
		inline int32_t reachOf(const std::vector<Pt> &threats, Pt p, int32_t cap = 99) {
			int32_t r = cap;
			for (const auto &t : threats) {
				r = std::min(r, t.z == p.z ? reach(t, p) : cap);
			}
			return r;
		}
		// Walk cost from every tile to `goal` (orthogonal 1, diagonal DIAG_COST); INT32_MAX = unreachable. `goal` itself
		// may be a non-walkable tile (a trap / the beer: the walk ends next to it).
		inline std::vector<int32_t> field(const Grid &g, Pt goal) {
			std::vector<int32_t> d(g.cell.size(), INT32_MAX);
			if (!g.in(goal.x, goal.y)) {
				return d;
			}
			using Node = std::pair<int32_t, int32_t>; // (cost, index) as a min-heap
			std::vector<Node> heap;
			auto push = [&](int32_t cost, size_t i) {
				heap.emplace_back(-cost, static_cast<int32_t>(i));
				std::push_heap(heap.begin(), heap.end());
			};
			d[g.idx(goal.x, goal.y)] = 0;
			push(0, g.idx(goal.x, goal.y));
			while (!heap.empty()) {
				std::pop_heap(heap.begin(), heap.end());
				const auto [nc, ni] = heap.back();
				heap.pop_back();
				const int32_t cost = -nc;
				if (cost > d[static_cast<size_t>(ni)]) {
					continue;
				}
				const int32_t x = g.x0 + ni % g.w, y = g.y0 + ni / g.w;
				for (int32_t dx = -1; dx <= 1; ++dx) {
					for (int32_t dy = -1; dy <= 1; ++dy) {
						if ((dx == 0 && dy == 0) || !g.walk(x + dx, y + dy)) {
							continue;
						}
						const int32_t c2 = cost + (dx != 0 && dy != 0 ? DIAG_COST : 1);
						const size_t j = g.idx(x + dx, y + dy);
						if (c2 < d[j]) {
							d[j] = c2;
							push(c2, j);
						}
					}
				}
			}
			return d;
		}
		// The chasers one orthogonal step closer to `p` (a monster's A* prefers the orthogonal step that shortens the
		// Manhattan distance most; one already next to `p` stays).
		inline std::vector<Pt> advance(const Grid &g, const std::vector<Pt> &threats, Pt p) {
			std::vector<Pt> out;
			for (const auto &t : threats) {
				Pt b = t;
				int32_t bd = std::abs(t.x - p.x) + std::abs(t.y - p.y);
				if (reach(t, p) > 0) {
					for (const auto &d : { std::pair { 1, 0 }, std::pair { -1, 0 }, std::pair { 0, 1 }, std::pair { 0, -1 } }) {
						const int32_t qx = t.x + d.first, qy = t.y + d.second;
						const int32_t qd = std::abs(qx - p.x) + std::abs(qy - p.y);
						if (g.walk(qx, qy) && qd < bd) {
							b = { qx, qy, t.z };
							bd = qd;
						}
					}
				}
				out.push_back(b);
			}
			return out;
		}
		// The next tile for a bot at `me` (me itself = stay): never a tile next to a chaser when any other is open, then
		// the safest up to `want` (reach >= want counts as safe), then the cheapest walk to the field's goal, orthogonal
		// before diagonal. `blocked` = tiles taken this moment (creatures, armed traps: a step disarms them).
		// Escape room: the tiles the bot reaches from `from` before any chaser does (its walk at `myMs` a step against
		// each chaser's field `thF` at `theirMs`, one step of margin). A corner or a dead end has a handful; the open
		// floor dozens (debug trace: a bot fled into the casks' corner, one tile ahead of an elemental, and was hit 9 times
		// there: the one-move look-ahead saw no wall).
		inline constexpr int32_t ROOM_TRAPPED = 12, ROOM_WANT = 80;
		inline int32_t escapeRoom(const Grid &g, Pt from, const std::vector<std::vector<int32_t>> &thF, int32_t myMs, int32_t theirMs) {
			const auto mine = field(g, from);
			int32_t n = 0;
			for (size_t i = 0; i < mine.size(); ++i) {
				if (mine[i] == INT32_MAX || g.cell[i] == 0) {
					continue;
				}
				int64_t theirs = INT64_MAX;
				for (const auto &f : thF) {
					if (f[i] != INT32_MAX) {
						theirs = std::min<int64_t>(theirs, static_cast<int64_t>(f[i] - 1) * theirMs);
					}
				}
				if (static_cast<int64_t>(mine[i]) * myMs < theirs) {
					++n;
				}
			}
			return n;
		}
		// #feast-wins: where to run with two or more chasers close: the tile of the bot's own escape region (reached before every
		// chaser, as escapeRoom counts) that is deepest in it and open around (walkable tiles within 2), not too far. A fixed
		// "open floor" goal sat behind the pack half the time and the bot ran into a wall the other way (debug c745e7d5: 6 hits
		// in 14 s in the north-west corner). Returns `me` when the bot has no region left.
		inline Pt safeGoal(const Grid &g, Pt me, const std::vector<Pt> &threats, int32_t myMs, int32_t theirMs) {
			const auto mine = field(g, me);
			std::vector<std::vector<int32_t>> thF;
			for (const auto &t : threats) {
				if (t.z == me.z) {
					thF.push_back(field(g, t));
				}
			}
			Pt best = me;
			int64_t bestScore = INT64_MIN;
			const int64_t tm = std::max(1, theirMs);
			for (int32_t y = g.y0; y < g.y0 + g.h; ++y) {
				for (int32_t x = g.x0; x < g.x0 + g.w; ++x) {
					const size_t i = g.idx(x, y);
					if (!g.walk(x, y) || mine[i] == INT32_MAX) {
						continue;
					}
					int64_t theirs = INT64_MAX / 4;
					for (const auto &f : thF) {
						if (f[i] != INT32_MAX) {
							theirs = std::min<int64_t>(theirs, static_cast<int64_t>(f[i] - 1) * tm);
						}
					}
					const int64_t myT = static_cast<int64_t>(mine[i]) * myMs;
					if (myT >= theirs) {
						continue;
					}
					int32_t open2 = 0;
					for (int32_t dy = -2; dy <= 2; ++dy) {
						for (int32_t dx = -2; dx <= 2; ++dx) {
							open2 += (dx != 0 || dy != 0) && g.walk(x + dx, y + dy) ? 1 : 0;
						}
					}
					const int64_t thTiles = std::min<int64_t>(theirs / tm, 12);
					const int64_t score = thTiles * 10 + open2 * 3 - static_cast<int64_t>(mine[i]) * 2;
					if (score > bestScore) {
						bestScore = score;
						best = { x, y, me.z };
					}
				}
			}
			return best;
		}
		inline Pt kiteStep(const Grid &g, Pt me, const std::vector<Pt> &threats, const std::vector<Pt> &blocked, const std::vector<int32_t> &fld, int32_t want,
		                   const std::vector<std::vector<int32_t>> *thF = nullptr, int32_t myMs = 1, int32_t theirMs = 1) {
			auto isBlocked = [&](int32_t x, int32_t y) {
				for (const auto &b : blocked) {
					if (b.x == x && b.y == y) {
						return true;
					}
				}
				return false;
			};
			auto open = [&](int32_t x, int32_t y) {
				return g.walk(x, y) && !isBlocked(x, y);
			};
			auto advanced = [&](Pt p) {
				return advance(g, threats, p);
			};
			Pt best = me;
			int64_t bestScore = INT64_MIN;
			for (int32_t dx = -1; dx <= 1; ++dx) {
				for (int32_t dy = -1; dy <= 1; ++dy) {
					const bool stay = dx == 0 && dy == 0;
					const Pt p { me.x + dx, me.y + dy, me.z };
					if (!stay && !open(p.x, p.y)) {
						continue;
					}
					const bool diag = dx != 0 && dy != 0;
					// a diagonal step takes 3 steps' time: count the chasers as that much closer
					int32_t safe = reachOf(threats, p) - (diag ? DIAG_COST - 1 : 0);
					if (!threats.empty() && safe < want + 2) {
						// look one move ahead: the chasers step toward p, then the best orthogonal step from p (a corner or
						// a wall with a chaser coming has none: arm a1-a4 bots were pinned there)
						const auto next = advanced(p);
						int32_t after = reachOf(next, p);
						for (const auto &d : { std::pair { 1, 0 }, std::pair { -1, 0 }, std::pair { 0, 1 }, std::pair { 0, -1 } }) {
							if (open(p.x + d.first, p.y + d.second)) {
								after = std::max(after, reachOf(next, { p.x + d.first, p.y + d.second, p.z }));
							}
						}
						safe = std::min(safe, after);
					}
					int64_t roomCost = 0;
					if (thF && !thF->empty() && reachOf(threats, p) <= 4) {
						const int32_t room = escapeRoom(g, p, *thF, myMs, theirMs);
						if (room < ROOM_TRAPPED) {
							safe = std::min(safe, 0); // a dead end counts as next to the chaser
						}
						roomCost = static_cast<int64_t>(std::max(0, ROOM_WANT - room)) * 40; // a tile of room = 4 steps of the walk
					}
					safe = std::min(safe, want);
					const int32_t togo = g.in(p.x, p.y) && fld[g.idx(p.x, p.y)] != INT32_MAX ? fld[g.idx(p.x, p.y)] : 999;
					// In reach of a chaser every tile scores 0: then away from them (the summed distance, 8 at most each) and
					// never stand (debug trace: a bot next to two elementals stayed 7 s on one tile, 9 hits).
					int64_t away = 0;
					if (safe <= 0) {
						for (const auto &t : threats) {
							away += std::min(8, std::abs(t.x - p.x) + std::abs(t.y - p.y));
						}
					}
					const int64_t stuck = stay && !threats.empty() && reachOf(threats, me) == 0 ? 2000 : 0;
					const int64_t score = static_cast<int64_t>(safe) * 100000 + away * 60 - stuck - roomCost - static_cast<int64_t>(togo) * 10 - (diag ? 5 : 0) - (stay ? 0 : 1);
					if (score > bestScore) {
						bestScore = score;
						best = p;
					}
				}
			}
			return best;
		}
		// Several kite steps at once: the engine decides for an awake bot about every 0.5 s (debug trace: 520-560 ms), so
		// one queued step a decision capped a bot at ~2 steps/s, the elementals' own pace (a level-118 bot boxed in by
		// three). Each step is kiteStep's, the chasers advanced by the time the steps take: `myStepMs` a step of the bot
		// (an orthogonal one), `theirStepMs` a chaser's. Stops at a stay.
		inline std::vector<Pt> kitePath(const Grid &g, Pt me, std::vector<Pt> threats, const std::vector<Pt> &blocked, const std::vector<int32_t> &fld, int32_t want,
		                                 int32_t steps, int32_t myStepMs, int32_t theirStepMs) {
			std::vector<Pt> out;
			int64_t mine = 0, theirs = 0;
			Pt cur = me;
			std::vector<std::vector<int32_t>> thF;
			for (const auto &t : threats) {
				thF.push_back(field(g, t));
			}
			for (int32_t i = 0; i < steps; ++i) {
				// the escape room weighs the first two steps (the chasers' fields are this moment's)
				const Pt n = kiteStep(g, cur, threats, blocked, fld, want, i < 2 ? &thF : nullptr, std::max(1, myStepMs), std::max(1, theirStepMs));
				if (n.x == cur.x && n.y == cur.y) {
					break;
				}
				out.push_back(n);
				mine += static_cast<int64_t>(std::max(1, myStepMs)) * (n.x != cur.x && n.y != cur.y ? DIAG_COST : 1);
				cur = n;
				while (theirStepMs > 0 && theirs + theirStepMs <= mine) {
					theirs += theirStepMs;
					threats = advance(g, threats, cur);
				}
			}
			return out;
		}
		// Where the herder stands so a captured beer (it runs from the nearest player) runs toward `casks`: on its far
		// side, 2 tiles off (1 when nothing at 2 is), the tile most opposite the casks, the herder's nearest of equals.
		// A beer against a wall has no far side at 2: the old "behind or the beer's own tile" goal put three bots on its
		// casks side and the beer stayed in the east nook for 4 minutes (debug trace, 3/4 delivered).
		inline Pt herdSpot(const Grid &g, Pt beer, Pt casks, Pt me) {
			const int32_t vx = casks.x - beer.x, vy = casks.y - beer.y;
			Pt best = beer;
			int64_t bestScore = INT64_MAX;
			for (const int32_t d : { 2, 1 }) {
				for (int32_t dx = -d; dx <= d; ++dx) {
					for (int32_t dy = -d; dy <= d; ++dy) {
						if (std::max(std::abs(dx), std::abs(dy)) != d || !g.walk(beer.x + dx, beer.y + dy)) {
							continue;
						}
						const int64_t dot = static_cast<int64_t>(dx) * vx + static_cast<int64_t>(dy) * vy;
						// the far side at 2, then at 1, then the least wrong anywhere
						const int64_t tier = dot < 0 ? (d == 2 ? 0 : 1) : 2;
						const int64_t score = tier * 100000000 + dot * 1000 + std::abs(beer.x + dx - me.x) + std::abs(beer.y + dy - me.y);
						if (score < bestScore) {
							bestScore = score;
							best = { beer.x + dx, beer.y + dy, beer.z };
						}
					}
				}
			}
			return best;
		}
		// The step a captured beer takes away from a player at `h` (it runs from the nearest player): the open neighbour
		// farthest from h (Chebyshev, then the walk), of equals the worst for the herd (farthest from the casks by
		// `toCasks`); itself when no step gets it farther. A model of the monster's flee step, kept pessimistic.
		inline Pt fleeStep(const Grid &g, Pt beer, Pt h, const std::vector<int32_t> &toCasks) {
			auto away = [&](Pt p) {
				return std::max(std::abs(p.x - h.x), std::abs(p.y - h.y)) * 100 + std::abs(p.x - h.x) + std::abs(p.y - h.y);
			};
			Pt best = beer;
			int32_t bestFar = away(beer), bestTo = toCasks[g.idx(beer.x, beer.y)];
			for (int32_t dx = -1; dx <= 1; ++dx) {
				for (int32_t dy = -1; dy <= 1; ++dy) {
					const Pt n { beer.x + dx, beer.y + dy, beer.z };
					if ((dx == 0 && dy == 0) || !g.walk(n.x, n.y) || (n.x == h.x && n.y == h.y)) {
						continue;
					}
					const int32_t f = away(n), to = toCasks[g.idx(n.x, n.y)];
					if (f > bestFar || (f == bestFar && to > bestTo)) {
						best = n;
						bestFar = f;
						bestTo = to;
					}
				}
			}
			return best;
		}
		// The herder's tile, 1-2 off the beer, whose flee step brings the beer nearest the casks (`toCasks` = the walk
		// field from them); of equals 2 off, then the herder's nearest. A beer in a nook has no "far side": from the
		// side it slides along the wall (arm b1: two beers sat in the east nook and by the exit for 95 s while the
		// herders stood on their casks side).
		inline Pt herdSpotFlee(const Grid &g, Pt beer, const std::vector<int32_t> &toCasks, Pt me, const std::vector<Pt> &avoid = {}) {
			if (!g.walk(beer.x, beer.y) || toCasks[g.idx(beer.x, beer.y)] == INT32_MAX) {
				return { 0, 0, 0 };
			}
			Pt best { 0, 0, 0 };
			int64_t bestScore = INT64_MAX;
			for (int32_t dx = -2; dx <= 2; ++dx) {
				for (int32_t dy = -2; dy <= 2; ++dy) {
					const Pt h { beer.x + dx, beer.y + dy, beer.z };
					bool skip = (dx == 0 && dy == 0) || !g.walk(h.x, h.y);
					for (const auto &a : avoid) {
						skip = skip || (a.x == h.x && a.y == h.y); // tried: the beer did not move from there
					}
					if (skip) {
						continue;
					}
					const Pt n = fleeStep(g, beer, h, toCasks);
					const int64_t to = toCasks[g.idx(n.x, n.y)];
					const int32_t d = std::max(std::abs(dx), std::abs(dy));
					const int64_t score = to * 1000 + (d == 2 ? 0 : 100) + std::max(std::abs(h.x - me.x), std::abs(h.y - me.y));
					if (score < bestScore) {
						bestScore = score;
						best = h;
					}
				}
			}
			return best;
		}
		// The herder's tile from the beer's way to the casks: the beer's next tile down `toCasks` (orthogonal first),
		// the herder 2 (else 1) tiles the other way, so the beer runs from it along its way round the cauldron and the
		// treasure. The stock monster flees by keeping its distance (Monster fpp keepDistance, up to the view range)
		// along a path, not by a straight step: a straight push stalls behind furniture (arm b2: the last beer circled the
		// cauldron 100 s). {0,0,0} = no such tile (fall back to herdSpotFlee).
		inline Pt herdSpotGrad(const Grid &g, Pt beer, const std::vector<int32_t> &toCasks, const std::vector<Pt> &avoid = {}) {
			if (!g.walk(beer.x, beer.y) || toCasks[g.idx(beer.x, beer.y)] == INT32_MAX) {
				return { 0, 0, 0 };
			}
			int32_t bx = 0, by = 0, best = toCasks[g.idx(beer.x, beer.y)];
			for (const auto &d : { std::pair { 1, 0 }, std::pair { -1, 0 }, std::pair { 0, 1 }, std::pair { 0, -1 }, std::pair { 1, 1 }, std::pair { 1, -1 }, std::pair { -1, 1 }, std::pair { -1, -1 } }) {
				const int32_t nx = beer.x + d.first, ny = beer.y + d.second;
				if (g.walk(nx, ny) && toCasks[g.idx(nx, ny)] < best) {
					best = toCasks[g.idx(nx, ny)];
					bx = d.first;
					by = d.second;
				}
			}
			if (bx == 0 && by == 0) {
				return { 0, 0, 0 };
			}
			for (const int32_t k : { 2, 1 }) {
				const Pt h { beer.x - bx * k, beer.y - by * k, beer.z };
				bool ok = g.walk(h.x, h.y) && (k == 1 || g.walk(beer.x - bx, beer.y - by));
				for (const auto &a : avoid) {
					ok = ok && !(a.x == h.x && a.y == h.y);
				}
				if (ok) {
					return h;
				}
			}
			return { 0, 0, 0 };
		}
		// Where to stand so a chaser at `c` walks onto `over` (an armed trap; the angry king onto the strong beer's side):
		// on `over`'s far side from the chaser, `k` tiles on the axis the chaser is farther along (chasers close in
		// orthogonally, so a chaser on that line walks the line). {0,0,0} = none walkable.
		inline Pt lureSpot(const Grid &g, Pt c, Pt over) {
			const int32_t dx = over.x - c.x, dy = over.y - c.y;
			const int32_t sx = dx > 0 ? 1 : (dx < 0 ? -1 : 0), sy = dy > 0 ? 1 : (dy < 0 ? -1 : 0);
			std::array<std::pair<int32_t, int32_t>, 4> axes;
			if (std::abs(dx) >= std::abs(dy)) {
				axes = { { { sx != 0 ? sx : 1, 0 }, { 0, sy != 0 ? sy : 1 }, { 0, sy != 0 ? -sy : -1 }, { sx != 0 ? -sx : -1, 0 } } };
			} else {
				axes = { { { 0, sy != 0 ? sy : 1 }, { sx != 0 ? sx : 1, 0 }, { sx != 0 ? -sx : -1, 0 }, { 0, sy != 0 ? -sy : -1 } } };
			}
			for (size_t a = 0; a < 3; ++a) { // never the chaser's own side
				for (const int32_t k : { 2, 3 }) { // never 1: the chaser on the trap would stand next to the bot (arm b1: 3 hits in 4 s)
					const Pt p { over.x + axes[a].first * k, over.y + axes[a].second * k, over.z };
					// the tiles between must be open too, or the chaser walks round
					bool open = g.walk(p.x, p.y);
					for (int32_t i = 1; open && i < k; ++i) {
						open = g.walk(over.x + axes[a].first * i, over.y + axes[a].second * i);
					}
					if (open) {
						return p;
					}
				}
			}
			return {};
		}
		// The trap a bot works with: the cheapest to walk to (its field `fromMe`) whose tile no chaser is about to reach
		// (reach >= 2) and that another bot has not taken; ties: an armed one first. -1 = none.
		struct Trap {
			Pt at;
			bool armed = false;
			bool taken = false; // another bot's
		};
		inline int32_t pickTrap(const Grid &g, const std::vector<Trap> &traps, const std::vector<int32_t> &fromMe, const std::vector<Pt> &threats) {
			int32_t best = -1;
			int64_t bestScore = INT64_MAX;
			for (size_t i = 0; i < traps.size(); ++i) {
				const auto &t = traps[i];
				if (t.taken || !g.in(t.at.x, t.at.y) || reachOf(threats, t.at) < 2) {
					continue;
				}
				// the walk to a tile next to it: the field is from the bot, so the cheapest neighbour
				int32_t walk = INT32_MAX;
				for (int32_t dx = -1; dx <= 1; ++dx) {
					for (int32_t dy = -1; dy <= 1; ++dy) {
						if (g.walk(t.at.x + dx, t.at.y + dy)) {
							walk = std::min(walk, fromMe[g.idx(t.at.x + dx, t.at.y + dy)]);
						}
					}
				}
				if (walk == INT32_MAX) {
					continue;
				}
				const int64_t score = static_cast<int64_t>(walk) * 10 - (t.armed ? 15 : 0);
				if (score < bestScore) {
					bestScore = score;
					best = static_cast<int32_t>(i);
				}
			}
			return best;
		}
		// Stew: who fetches a wish. Each bot of the team waits at its own table (rank in guid order: north, west, east,
		// south, the wood corner: the official layout), and the bot whose table is nearest the wished heap fetches it
		// (ties: the lower rank), as players split the tables between them. `stations` in rank order.
		inline size_t fetcherRank(const std::vector<Pt> &stations, Pt pile) {
			size_t best = 0;
			for (size_t i = 1; i < stations.size(); ++i) {
				if (cheb(stations[i], pile) < cheb(stations[best], pile)) {
					best = i;
				}
			}
			return best;
		}
	} // namespace feast

	namespace winterlight {
		// What a bot hunts on Percht Island (lower-case creature names, data-global/.../island-monster.xml):
		// the three hostile island creatures. Never a Bonny Bunny (harmless, and the disguise's soft-hammer
		// target), an Animated Snowman (a player's own craft), or anything of the queen's fight (The Percht
		// Queen, Percht Minion, Warm Fire: the throne room is the quest's, players only).
		inline bool isPrey(const std::string &lowerName) {
			return lowerName == "percht" || lowerName == "schiach" || lowerName == "baleful bunny";
		}
		// Index of a prey name for the per-creature kill counters (0 percht, 1 schiach, 2 baleful bunny, -1 other).
		inline int32_t preyIndex(const std::string &lowerName) {
			return lowerName == "percht" ? 0 : (lowerName == "schiach" ? 1 : (lowerName == "baleful bunny" ? 2 : -1));
		}
	} // namespace winterlight

	// Nightmare Isles Mini World Change. Not an event strategy: the isles are an
	// ordinary hunt (hunt scripts 2070 / 2182 / 2183, one per portal) whose only way in is a world change portal. The server's
	// data-global/scripts/world_changes/nightmare_isles.lua loads, at boot, one of three overlays (a random
	// pick at every startup, as upstream does; the picked one sets its GlobalStorage.WorldBoard.NightmareIsle
	// storage). Each
	// puts a "dimensional portal" (item 10840/10842, a MoveEvent on its unique id, not a Teleport item) on
	// the Darama mainland; stepping on it moves the player to LANDING. The isle exit (uid 35020) sends the
	// player to the open portal's exit tile. The isle creatures are base-map spawns (all year).
	namespace nightmare {
		struct Portal {
			const char* name;
			Pt gate;         // the portal tile (overlay item with uid `uid`)
			uint16_t uid;
			Pt exit;         // where the isle exit (uid 35020) puts a player while this portal is open
			uint32_t townId; // the hunt's town (13 Darashia, 10 Ankrahmun)
		};
		// Order = nightmareIsleConfig in nightmare_isles.lua.
		inline constexpr Portal PORTALS[3] = {
			{ "Ankrahmun north", { 33255, 32676, 7 }, 64003, { 33255, 32678, 7 }, 10 },
			{ "Darashia north", { 33215, 32271, 7 }, 64002, { 33215, 32273, 7 }, 13 },
			{ "Darashia west", { 33033, 32398, 7 }, 64001, { 33032, 32400, 7 }, 13 },
		};
		inline constexpr Pt LANDING { 33497, 32616, 8 };   // every portal's destination
		inline constexpr Pt ISLE_EXIT { 33498, 32613, 8 }; // uid 35020 (startup/tables/teleport.lua)

		// The portal whose gate tile is `p`, -1 = none.
		inline int32_t portalAt(const Pt &p) {
			for (int32_t i = 0; i < 3; ++i) {
				const Pt &g = PORTALS[i].gate;
				if (g.x == p.x && g.y == p.y && g.z == p.z) {
					return i;
				}
			}
			return -1;
		}
		// The portal of the unique id an item on a gate tile carries, -1 = none.
		inline int32_t portalOfUid(uint16_t uid) {
			for (int32_t i = 0; i < 3; ++i) {
				if (PORTALS[i].uid == uid) {
					return i;
				}
			}
			return -1;
		}
		// The portal a hunt goes through: the first travel_to row on a gate tile, -1 = an ordinary hunt.
		inline int32_t portalOfLeg(const std::vector<Pt> &travelTo) {
			for (const auto &p : travelTo) {
				const int32_t i = portalAt(p);
				if (i >= 0) {
					return i;
				}
			}
			return -1;
		}
		// Pick gate: a hunt through portal `need` is offered only while that portal is on the map
		// (`open` = the portal found on its gate tile, -1 = none). Every other hunt is not affected.
		enum class Pick : uint8_t { NOT_SEASONAL = 0, OPEN, CLOSED };
		inline Pick pickVerdict(int32_t need, int32_t open) {
			if (need < 0) {
				return Pick::NOT_SEASONAL;
			}
			return need == open ? Pick::OPEN : Pick::CLOSED;
		}
		// The landing row of a hunt's teleport-step: `via=portal` when the core's MoveEvent put the bot there
		// (it stands within 1 tile of the row when the row runs), `bridge` when the engine's TELEPORT row had
		// to move it (the step failed; acceptance: 0).
		inline bool viaPortal(const Pt &bot, const Pt &row) {
			return bot.z == row.z && cheb(bot, row) <= 1;
		}
	} // namespace nightmare

	// The six calendar events (the official data per event): one node list, read by
	// the engine per event. A dialog is finished first; a bot with nothing left goes; a foe in view is fought (the
	// piñatas, the raid, the pests), then the job in reach (nest, table, cauldron, vat tile, tag, wish); the run's time
	// ends it between jobs; then the NPC that opens the next step; else it searches (walks to where the job is).
	inline Strategy calStrategy(const char* name, bool fights) {
		return Strategy { name,
			              {
							  { "event_over", pred::over, Act::LEAVE, 99 },
							  { "low_hp", pred::calLowHp, Act::RETREAT, 98 },
							  { "talking", pred::calTalking, Act::TALK, 97 },
							  { "done", pred::calDone, Act::LEAVE, 96 },
							  { "fight", pred::calFight, Act::ATTACK, 92 },
							  { "perform_time", pred::calTimeUp, Act::LEAVE, 90 },
							  { "work", pred::calWork, Act::PLAY, 85 },
							  { "talk_npc", pred::calNeedTalk, Act::TALK, 70 },
							  { "search", pred::always, Act::SEARCH, 10 },
						  },
			              { fights, true, true } };
	}
	inline const Strategy &springNests() {
		static const Strategy s = calStrategy("spring:nests", false);
		return s;
	}
	inline const Strategy &anniPinata() {
		static const Strategy s = calStrategy("anniversary:pinatas", true);
		return s;
	}
	inline const Strategy &anniRags() {
		static const Strategy s = calStrategy("anniversary:rags", false);
		return s;
	}
	inline const Strategy &bewCauldron() {
		static const Strategy s = calStrategy("bewitched:cauldron", true);
		return s;
	}
	inline const Strategy &vintageCellar() {
		static const Strategy s = calStrategy("vintage:cellar", true);
		return s;
	}
	inline const Strategy &coloursTag() {
		static const Strategy s = calStrategy("colours:tag", false);
		return s;
	}
	inline const Strategy &lullabyInfant() {
		static const Strategy s = calStrategy("lullaby:infant", false);
		return s;
	}

	inline const Strategy &strategyFor(EventId e, int32_t stage) {
		switch (e) {
			case EventId::SPRING_NESTS:
				return springNests();
			case EventId::ANNI_PINATA:
				return anniPinata();
			case EventId::ANNI_RAGS:
				return anniRags();
			case EventId::BEW_CAULDRON:
				return bewCauldron();
			case EventId::VINTAGE_CELLAR:
				return vintageCellar();
			case EventId::COLOURS_TAG:
				return coloursTag();
			case EventId::LULLABY_INFANT:
				return lullabyInfant();
			default:
				break;
		}
		if (e == EventId::GRYNCH) {
			return grynchRaid();
		}
		if (e == EventId::SANTA) {
			return santaVisit();
		}
		if (e == EventId::WINTERLIGHT) {
			return winterlightHunt();
		}
		if (e == EventId::ORCS_ISLAND) {
			return orcsIslandHunt();
		}
		if (e == EventId::ORCS_SCHNITZEL) {
			return orcsSchnitzel();
		}
		if (e == EventId::ORCS_FEEDING) {
			return orcsFeeding();
		}
		if (e == EventId::DEVO_INCARNATION) {
			return devoIncarnation();
		}
		if (e == EventId::DEVO_REWARD) {
			return devoReward();
		}
		if (e == EventId::NIM_HEIST) {
			return nimHeist();
		}
		if (e == EventId::LCS_ROUND) {
			return lcsRound();
		}
		if (e == EventId::PD_SCUM) {
			return pdScum();
		}
		if (e == EventId::PD_CREW) {
			return pdCrew();
		}
		if (e == EventId::ORCS_GAMES) {
			return orcsGames();
		}
		if (e == EventId::ORCS_FEAST) {
			return orcsFeast();
		}
		if (e == EventId::DEVO_GIRL) {
			return devoGirl();
		}
		if (e == EventId::DEVO_LAIR) {
			return devoLair();
		}
		if (e == EventId::LIGHTBEARER) {
			return lightbearerBasins();
		}
		if (e == EventId::HALLOWEEN) {
			return halloweenPumpkin();
		}
		if (e == EventId::FULL_MOON) {
			return fullMoonHunt();
		}
		if (e == EventId::STAMPEDE) {
			return stampedeHunt();
		}
		if (e == EventId::FURY_GATES) {
			return furyHunt();
		}
		return stage == 1 ? cakeGolems() : (stage == 3 ? cakeMark() : cakeEat());
	}

	// ---- A Piece of Cake stage 1 (cake strategy only): lure budget, roles, city choice, lure geometry.
	// Kept in botevent::cake so the generic event layer stays event-agnostic.
	namespace cake {

	// ---- A Piece of Cake stage 1: lure budget, roles, city choice -------------------------------
	// The core needs BOTH goals (checkStage1Complete): 200 substances delivered and 200 golems
	// lured. A golem is spent either way, and a raid brings 20 per city per hour, so the golem
	// budget is shared: a killed golem yields a substance only dropPct % of the time (cake_golem.lua
	// loot chance 50000/100000), a lured one always counts. The share of golems kept back for luring
	// follows what is still missing.
	struct LureBudget {
		int32_t lured = 0, lureGoal = 200;
		int32_t substances = 0, held = 0, subGoal = 200; // held = substances bots carry, not yet delivered
		int32_t dropPct = 50;
	};
	inline int32_t luresLeft(const LureBudget &b) {
		return std::max(0, b.lureGoal - b.lured);
	}
	// Golem kills still needed for the substance goal (held substances count as delivered).
	inline int32_t killsLeft(const LureBudget &b) {
		const int32_t subs = std::max(0, b.subGoal - b.substances - b.held);
		return b.dropPct > 0 ? (subs * 100 + b.dropPct - 1) / b.dropPct : subs;
	}
	// Percent of a city's golems kept back for luring. 0 = lure goal met (kill everything),
	// 100 = substance goal met (lure everything). In between it is the missing lures' share of the
	// golems still needed, clamped to 10..90 so neither counter ever stalls while both are open.
	inline int32_t lureSharePct(const LureBudget &b) {
		const int32_t l = luresLeft(b), k = killsLeft(b);
		if (l == 0) {
			return 0;
		}
		if (k == 0) {
			return 100;
		}
		return std::clamp(static_cast<int32_t>(static_cast<int64_t>(l) * 100 / (l + k)), 10, 90);
	}
	// Owner decision (2026-12-13, #10): stage 1 runs SEQUENTIALLY on the world's own counters, not
	// as a concurrent split. Phase A (KILL): while the core's substancesDelivered < goal, event bots
	// kill golems, loot and deliver; nobody lures. Phase B (LURE): from the moment the core counts
	// the substance goal, every event bot lures and none kills. Returns the lure share the rest of
	// the cake code reads: 0 = phase A (or lures done), 100 = phase B. Carried substances do not
	// count: the switch waits for the core (a few extra kills, never a stalled substance goal).
	enum class Stage1Phase : uint8_t { KILL,
		                               LURE,
		                               DONE };
	inline Stage1Phase stage1Phase(const LureBudget &b) {
		if (b.lured >= b.lureGoal && b.substances >= b.subGoal) {
			return Stage1Phase::DONE;
		}
		return b.substances >= b.subGoal ? Stage1Phase::LURE : Stage1Phase::KILL;
	}
	inline const char* stage1PhaseName(Stage1Phase p) {
		static const char* n[] = { "kill", "lure", "done" };
		return n[static_cast<uint8_t>(p)];
	}
	inline int32_t phaseSharePct(const LureBudget &b) {
		return stage1Phase(b) == Stage1Phase::LURE ? 100 : 0;
	}
	// May a killer start on a golem in this city? `spawned` = golems the city received since it was
	// last empty, `luredSince` = lures from it since then. The reserve is the lure share of what was
	// spawned, less what was already lured; killers stop at the reserve. With no lurer in the city
	// nobody would use the reserve, so killing goes on (a city never freezes on an idle reserve).
	inline bool killAllowed(int32_t live, int32_t spawned, int32_t luredSince, int32_t sharePct, int32_t lurersHere) {
		if (sharePct >= 100) {
			return false;
		}
		if (sharePct <= 0 || lurersHere <= 0) {
			return live > 0;
		}
		const int32_t reserve = std::max(0, (spawned * sharePct + 99) / 100 - luredSince);
		return live > reserve;
	}
	enum class Role : uint8_t { KILL,
		                        LURE };
	inline const char* roleName(Role r) {
		return r == Role::LURE ? "lure" : "kill";
	}
	// Bots per lure: a lure takes minutes, a kill seconds, so lurers get 1.5x the golem share of the
	// city's bots, but never more lurers than golems reserved for them (and at least one while lures
	// are missing and the city has a golem).
	// Lurer cap of a city, by its live golems: one lurer per 2 golems, at
	// most 6. Every lurer of a city drags to the same 2-tile machine and only one dances at a time;
	// lurers past that steal each other's aggro (scale2: 33 lurers in Edron, 391 starts, 21 lured).
	inline constexpr int32_t GOLEMS_PER_LURER = 2, MAX_LURERS_PER_CITY = 6;
	inline int32_t lurerCap(int32_t liveHere) {
		if (liveHere <= 0) {
			return 0;
		}
		return std::clamp((liveHere + GOLEMS_PER_LURER - 1) / GOLEMS_PER_LURER, 1, MAX_LURERS_PER_CITY);
	}
	inline int32_t wantLurers(int32_t botsHere, int32_t sharePct, int32_t liveHere) {
		if (sharePct <= 0 || liveHere <= 0) {
			return 0;
		}
		if (sharePct >= 100) {
			return std::max(1, std::min(botsHere, lurerCap(liveHere)));
		}
		const int32_t botPct = std::min(90, sharePct * 3 / 2);
		const int32_t byBots = (botsHere * botPct + 99) / 100;
		const int32_t byGolems = std::max(1, (liveHere * sharePct + 99) / 100);
		return std::max(1, std::min({ byBots, byGolems, lurerCap(liveHere) }));
	}
	// The role of one bot in its city: `lurersHere` = other bots of the city already luring,
	// `botsHere` = every event bot of the city including this one.
	inline Role chooseRole(int32_t lurersHere, int32_t botsHere, int32_t sharePct, int32_t liveHere) {
		return lurersHere < wantLurers(botsHere, sharePct, liveHere) ? Role::LURE : Role::KILL;
	}

	// Aggro by blocking (Monster::onCreatureMove, monster.cpp): a monster that follows its target
	// from 2+ tiles away and finds another opponent standing on the next tile towards it takes
	// that one as its target (`getDirectionTo(pos, followPos)`, exact diagonals only). A lurer
	// that wants a golem busy with someone else stands on this tile. False when the golem is
	// already next to its target (it is fighting it: no step, no switch).
	inline bool blockTile(Pt golem, Pt target, Pt &out) {
		if (golem.z != target.z || cheb(golem, target) <= 1) {
			return false;
		}
		const int32_t dx = target.x - golem.x, dy = target.y - golem.y;
		const int32_t ax = std::abs(dx), ay = std::abs(dy);
		const int32_t sx = dx > 0 ? 1 : (dx < 0 ? -1 : 0), sy = dy > 0 ? 1 : (dy < 0 ? -1 : 0);
		out = golem;
		if (ax > ay) {
			out.x += sx;
		} else if (ax < ay) {
			out.y += sy;
		} else {
			out.x += sx;
			out.y += sy;
		}
		return true;
	}

	// ---- v3 pick (#31): which golem a lurer takes ------------------------------------------------
	// v2 scale (403 attempts): success fell from 49 % for golems within 20 steps of the machine to
	// 19 % past 60 steps (a long drag meets more random re-targets: changeTarget 8 % / 4 s picks at
	// random among every player in view), and a golem with someone else next to it takes that one.
	// So: the walk cost to the machine weighs as much as the bot's own distance (v2: a tenth), a far
	// golem pays extra, and a golem with another player within 1 tile (as near as the lurer gets) is
	// not taken unless it already hunts the lurer.
	enum class GolemAim : uint8_t { NONE, // no target
		                            SELF, // already on the lurer
		                            OTHER_BLOCKABLE, // following someone from 2+ tiles, its next step is free
		                            OTHER_BLOCKED, // following someone from 2+ tiles, its next step is taken
		                            OTHER_ADJACENT }; // fighting someone next to it
	struct PickIn {
		int32_t dist = 0; // Chebyshev, lurer -> golem
		int32_t field = 0; // golem's walk cost to the machine (FIELD_INF: unreachable)
		GolemAim aim = GolemAim::NONE;
		int32_t closer = 0; // other players within 1 tile of the golem
		int32_t crowd = 0; // other players 2-3 tiles from the golem
	};
	inline constexpr int32_t PICK_SKIP = INT32_MAX;
	inline constexpr int32_t PICK_FAR_FIELD = 600; // ~60 steps: past it each field point costs 3x
	inline int32_t pickScore(const PickIn &p) {
		if (p.field >= 0xFFFF || p.aim == GolemAim::OTHER_ADJACENT) {
			return PICK_SKIP;
		}
		if (p.closer > 0 && p.aim != GolemAim::SELF) {
			return PICK_SKIP;
		}
		int32_t s = p.dist * 10 + p.field + std::max(0, p.field - PICK_FAR_FIELD) * 2 + p.crowd * 30;
		switch (p.aim) {
			case GolemAim::SELF:
				s -= 60;
				break;
			case GolemAim::OTHER_BLOCKABLE:
				s += 20;
				break;
			case GolemAim::OTHER_BLOCKED:
				s += 80;
				break;
			default:
				break;
		}
		return s;
	}

	// v3 drag (#31): the lurer steps on only while the golem is next to it. A golem following from
	// 2+ tiles takes any opponent that stands on its next step (Monster::onCreatureMove); at 1 tile
	// that rule does not apply, so the window in which a passer-by steals it is one golem step.
	inline constexpr int32_t DRAG_STEP_DIST = 1;

	// ---- A Piece of Cake stage 2: is the bot hungry? --------------------
	// The server's own limits (actions_cake_bite.lua), read from the player's storages: BitesThisWindow
	// counts only while BitesWindowStart equals the world's eatingWindowStartedAt; a bite needs the
	// 90 s cooldown since LastBiteAt; a closed window reopens on the next bite (fresh count). The bot
	// is FULL while it holds the cap in the open window, and it does not roll the cake again until
	// the next window opens.
	struct BiteState {
		int32_t bites = 0; // BitesThisWindow
		int64_t winStart = 0; // BitesWindowStart
		int64_t lastBite = 0; // LastBiteAt (os.time)
	};
	enum class Hunger : uint8_t { HUNGRY,
		                          FULL,
		                          COOLDOWN };
	inline const char* hungerName(Hunger h) {
		static const char* n[] = { "hungry", "full", "cooldown" };
		return n[static_cast<uint8_t>(h)];
	}
	inline Hunger hunger(const BiteState &b, bool windowActive, int64_t windowStart, int64_t nowSec, int32_t maxBites = 12, int32_t cooldownSec = 90) {
		if (windowActive && b.winStart == windowStart && b.bites >= maxBites) {
			return Hunger::FULL;
		}
		if (b.lastBite > 0 && nowSec - b.lastBite < cooldownSec) {
			return Hunger::COOLDOWN;
		}
		return Hunger::HUNGRY;
	}

	// City choice: live golems weighted against the trip (seconds, ~virtualEtaMs) and against the
	// crowd already headed there. A city with no golem scores 0 and is never picked. `roll` is any
	// non-negative number (the engine passes a random one; tests pass fixed ones).
	struct CityIn {
		int32_t live = 0;
		int32_t etaSec = 0;
		int32_t crowd = 0; // event bots already on this city (any phase)
	};
	inline int64_t cityScore(const CityIn &c) {
		if (c.live <= 0) {
			return 0;
		}
		const int64_t base = static_cast<int64_t>(c.live) * 100000 / (60 + std::max(0, c.etaSec));
		return std::max<int64_t>(1, base * c.live / (c.live + std::max(0, c.crowd)));
	}
	inline int32_t pickCity(const CityIn* cities, int32_t n, int32_t exclude, uint64_t roll) {
		int64_t sum = 0;
		for (int32_t i = 0; i < n; ++i) {
			sum += i == exclude ? 0 : cityScore(cities[i]);
		}
		if (sum <= 0) {
			return -1;
		}
		int64_t r = static_cast<int64_t>(roll % static_cast<uint64_t>(sum));
		for (int32_t i = 0; i < n; ++i) {
			const int64_t s = i == exclude ? 0 : cityScore(cities[i]);
			if (r < s) {
				return i;
			}
			r -= s;
		}
		return -1;
	}

	// ---- lure geometry (map-agnostic: the engine passes walkability callbacks) ------------------
	// The core's creature A* (map.cpp getPathMatching): 10 per straight step, 10 + 25 per diagonal.
	inline constexpr int32_t STEP_COST = 10, DIAG_COST = 35;
	inline constexpr uint16_t FIELD_INF = 0xFFFF;
	inline int32_t stepCost(int32_t dx, int32_t dy) {
		return (dx != 0 && dy != 0) ? DIAG_COST : STEP_COST;
	}

	// Walk-cost field to the nearest extraction tile over the tiles a golem can walk (static map:
	// no creatures). The bot walks it downhill and the golem chasing it follows the same corridor.
	struct Field {
		Box box;
		std::vector<uint16_t> d;
		int32_t w() const {
			return box.x1 - box.x0 + 1;
		}
		bool inside(Pt p) const {
			return p.x >= box.x0 && p.x <= box.x1 && p.y >= box.y0 && p.y <= box.y1;
		}
		uint16_t at(Pt p) const {
			return (inside(p) && !d.empty()) ? d[static_cast<size_t>((p.y - box.y0) * w() + (p.x - box.x0))] : FIELD_INF;
		}
		bool empty() const {
			return d.empty();
		}
	};
	template <class Walk>
	inline Field buildField(const Box &box, const std::vector<Pt> &goals, Walk walk) {
		Field f;
		f.box = box;
		const int32_t w = f.w(), h = box.y1 - box.y0 + 1;
		if (w <= 0 || h <= 0) {
			return f;
		}
		f.d.assign(static_cast<size_t>(w) * static_cast<size_t>(h), FIELD_INF);
		// Dijkstra with a bucket-free binary heap of (cost, index).
		std::vector<std::pair<int32_t, int32_t>> heap;
		auto push = [&](int32_t c, int32_t i) {
			heap.emplace_back(c, i);
			std::push_heap(heap.begin(), heap.end(), std::greater<>());
		};
		const int32_t z = goals.empty() ? 7 : goals.front().z;
		for (const auto &g : goals) {
			if (f.inside(g)) {
				const int32_t i = (g.y - box.y0) * w + (g.x - box.x0);
				f.d[static_cast<size_t>(i)] = 0;
				push(0, i);
			}
		}
		while (!heap.empty()) {
			std::pop_heap(heap.begin(), heap.end(), std::greater<>());
			const auto [c, i] = heap.back();
			heap.pop_back();
			if (c > f.d[static_cast<size_t>(i)]) {
				continue;
			}
			const int32_t x = box.x0 + i % w, y = box.y0 + i / w;
			for (int32_t dy = -1; dy <= 1; ++dy) {
				for (int32_t dx = -1; dx <= 1; ++dx) {
					if (dx == 0 && dy == 0) {
						continue;
					}
					const Pt n { x + dx, y + dy, z };
					if (!f.inside(n) || !walk(n)) {
						continue;
					}
					const int32_t nc = c + stepCost(dx, dy);
					const int32_t ni = (n.y - box.y0) * w + (n.x - box.x0);
					if (nc < f.d[static_cast<size_t>(ni)] && nc < FIELD_INF) {
						f.d[static_cast<size_t>(ni)] = static_cast<uint16_t>(nc);
						push(nc, ni);
					}
				}
			}
		}
		return f;
	}
	// The bot's next step down the field: the neighbour on a cheapest way to the machine that it can
	// stand on (stand(p) = walkable for the bot and free). False at the bottom or when boxed in.
	template <class Stand>
	inline bool downhill(const Field &f, Pt bot, Stand stand, Pt &out) {
		const uint16_t here = f.at(bot);
		int64_t best = INT64_MAX;
		bool found = false;
		for (int32_t dy = -1; dy <= 1; ++dy) {
			for (int32_t dx = -1; dx <= 1; ++dx) {
				if (dx == 0 && dy == 0) {
					continue;
				}
				const Pt n { bot.x + dx, bot.y + dy, bot.z };
				const uint16_t v = f.at(n);
				if (v == FIELD_INF || !stand(n)) {
					continue;
				}
				// Off the field (the bot stands where a golem cannot): the lowest neighbour. On it: the
				// neighbour on a cheapest way down (v + step == here); a level side-step round a blocker
				// only when nothing lower is free.
				if (here != FIELD_INF && v > here) {
					continue;
				}
				const int64_t c = here == FIELD_INF ? v : static_cast<int64_t>(v) + stepCost(dx, dy) + (v == here ? 100000 : 0);
				if (c < best) {
					best = c;
					out = n;
					found = true;
				}
			}
		}
		return found;
	}

	// v3 (#31): boxed in by a golem pack (camera arm: 6 golems round the lurer, one free tile, and
	// that one uphill: `downhill` takes nothing, the lure stalls). Step to the lowest free tile on
	// the field even if it is uphill; the pack shifts after it and the drag goes on.
	template <class Stand>
	inline bool escapeStep(const Field &f, Pt bot, Stand stand, Pt &out) {
		int64_t best = INT64_MAX;
		bool found = false;
		for (int32_t dy = -1; dy <= 1; ++dy) {
			for (int32_t dx = -1; dx <= 1; ++dx) {
				if (dx == 0 && dy == 0) {
					continue;
				}
				const Pt n { bot.x + dx, bot.y + dy, bot.z };
				const uint16_t v = f.at(n);
				if (v == FIELD_INF || !stand(n)) {
					continue;
				}
				const int64_t c = static_cast<int64_t>(v) * 10 + stepCost(dx, dy);
				if (c < best) {
					best = c;
					out = n;
					found = true;
				}
			}
		}
		return found;
	}

	// v3 (#31): the golem stands between the lurer and the machine (golem field < bot field; v2:
	// 21 of 70 `stalled` and 33 of 102 `lost_aggro` ended like this). Walking down the field would
	// mean walking into it, so `downhill` finds nothing. Go round it instead: a free tile within 2
	// of the golem that is lower on the field than the golem, the nearest to the bot (ties: lower
	// field). The bot's own path search does the walking round.
	template <class Stand>
	inline bool passTile(const Field &f, Pt golem, Pt bot, Stand stand, Pt &out) {
		const uint16_t gv = f.at(golem);
		if (gv == FIELD_INF || golem.z != bot.z) {
			return false;
		}
		int64_t best = INT64_MAX;
		bool found = false;
		for (int32_t dy = -2; dy <= 2; ++dy) {
			for (int32_t dx = -2; dx <= 2; ++dx) {
				if (dx == 0 && dy == 0) {
					continue;
				}
				const Pt n { golem.x + dx, golem.y + dy, golem.z };
				const uint16_t v = f.at(n);
				if (v == FIELD_INF || v >= gv || (n.x == bot.x && n.y == bot.y) || !stand(n)) {
					continue;
				}
				const int64_t c = static_cast<int64_t>(cheb(n, bot)) * 100000 + v;
				if (c < best) {
					best = c;
					out = n;
					found = true;
				}
			}
		}
		return found;
	}

	// Where does a chasing golem go next? The core's follow search (Monster::getPathSearchParams:
	// min = max target distance 1) ends on the FIRST tile it pops at distance 1 from its target, in
	// order of cost + heuristic. This replays that order on a small window: `walk(p)` = a golem can
	// step on p right now (static map AND no creature). Returns the tile the golem would end on and
	// whether it is the only one at that rank (a tie is the core's insertion order: unknown here).
	struct MatchResult {
		bool found = false;
		bool unique = false;
		bool adjacent = false; // the golem already stands next to `s` and will not move
		Pt tile;
	};
	template <class Walk>
	inline MatchResult golemFirstMatch(Pt g, Pt s, Walk walk, int32_t radius = 6) {
		MatchResult r;
		if (cheb(g, s) <= 1) {
			r.found = r.unique = r.adjacent = true;
			r.tile = g;
			return r;
		}
		const int32_t side = radius * 2 + 1;
		std::vector<int32_t> cost(static_cast<size_t>(side * side), INT32_MAX);
		auto idx = [&](Pt p) { return (p.y - (g.y - radius)) * side + (p.x - (g.x - radius)); };
		auto inWin = [&](Pt p) { return std::abs(p.x - g.x) <= radius && std::abs(p.y - g.y) <= radius; };
		std::vector<std::pair<int32_t, Pt>> open;
		auto cmp = [](const std::pair<int32_t, Pt> &a, const std::pair<int32_t, Pt> &b) { return a.first > b.first; };
		cost[static_cast<size_t>(idx(g))] = 0;
		open.push_back({ 0, g });
		while (!open.empty()) {
			std::pop_heap(open.begin(), open.end(), cmp);
			const auto [c, p] = open.back();
			open.pop_back();
			if (c > cost[static_cast<size_t>(idx(p))]) {
				continue;
			}
			for (int32_t dy = -1; dy <= 1; ++dy) {
				for (int32_t dx = -1; dx <= 1; ++dx) {
					if (dx == 0 && dy == 0) {
						continue;
					}
					const Pt n { p.x + dx, p.y + dy, p.z };
					if (!inWin(n) || (n.x == s.x && n.y == s.y) || !walk(n)) {
						continue;
					}
					const int32_t nc = c + stepCost(dx, dy);
					if (nc < cost[static_cast<size_t>(idx(n))]) {
						cost[static_cast<size_t>(idx(n))] = nc;
						open.push_back({ nc, n });
						std::push_heap(open.begin(), open.end(), cmp);
					}
				}
			}
		}
		const int32_t sX = std::abs(s.x - g.x), sY = std::abs(s.y - g.y);
		int32_t best = INT32_MAX, second = INT32_MAX;
		for (int32_t dy = -1; dy <= 1; ++dy) {
			for (int32_t dx = -1; dx <= 1; ++dx) {
				if (dx == 0 && dy == 0) {
					continue;
				}
				const Pt t { s.x + dx, s.y + dy, s.z };
				if (!inWin(t) || cost[static_cast<size_t>(idx(t))] == INT32_MAX) {
					continue;
				}
				const int32_t tdx = std::abs(s.x - t.x), tdy = std::abs(s.y - t.y);
				const int32_t rank = cost[static_cast<size_t>(idx(t))] + ((tdx - sX) << 3) + ((tdy - sY) << 3) + (std::max(tdx, tdy) << 3);
				if (rank < best) {
					second = best;
					best = rank;
					r.tile = t;
					r.found = true;
				} else if (rank < second) {
					second = rank;
				}
			}
		}
		r.unique = r.found && second > best;
		return r;
	}
	inline bool isGoal(const std::vector<Pt> &goals, Pt p) {
		return std::any_of(goals.begin(), goals.end(), [&](const Pt &g) { return g.x == p.x && g.y == p.y && g.z == p.z; });
	}
	// The stand for the last steps: a tile near the machine from which the golem's follow path ends
	// ON an extraction tile. When no single stand does it (the machine sits in a niche, or the golem
	// comes from the wrong side), the golem is walked round first: a breadth-first search over the
	// tiles the golem would stop on, up to `depth` stands, using only predictable (unique) stops in
	// between. Candidates are the tiles within 2 of a goal that the bot can stand on (stand(p)), never
	// next to the golem (it would stop there and hit). Returns the FIRST stand of the shortest plan;
	// `moves` = stands in the plan (1 = the golem steps on the machine from this stand).
	struct StandPick {
		bool found = false;
		bool unique = false;
		int32_t moves = 0;
		Pt stand;
		Pt via; // where the golem stops next (an extraction tile when moves == 1)
	};
	template <class Walk, class Stand>
	inline StandPick planStand(Pt golem, Pt bot, const std::vector<Pt> &goals, Walk walk, Stand stand, int32_t depth = 3) {
		std::vector<Pt> cands;
		for (const auto &x : goals) {
			for (int32_t dy = -2; dy <= 2; ++dy) {
				for (int32_t dx = -2; dx <= 2; ++dx) {
					const Pt s { x.x + dx, x.y + dy, x.z };
					if (std::none_of(cands.begin(), cands.end(), [&](const Pt &q) { return q.x == s.x && q.y == s.y; }) && stand(s)) {
						cands.push_back(s);
					}
				}
			}
		}
		struct Node {
			Pt g;
			Pt firstStand;
			Pt firstVia;
			bool firstUnique;
		};
		std::vector<Node> frontier { { golem, {}, {}, true } };
		std::vector<Pt> visited { golem };
		for (int32_t level = 1; level <= depth && !frontier.empty(); ++level) {
			StandPick best;
			int32_t bestScore = INT32_MIN;
			std::vector<Node> next;
			for (const auto &node : frontier) {
				for (const auto &s : cands) {
					if (cheb(node.g, s) < 2 || (s.x == node.g.x && s.y == node.g.y)) {
						continue;
					}
					const auto m = golemFirstMatch(node.g, s, walk);
					if (!m.found || m.adjacent) {
						continue;
					}
					const Pt fs = level == 1 ? s : node.firstStand;
					const Pt fv = level == 1 ? m.tile : node.firstVia;
					const bool fu = level == 1 ? m.unique : node.firstUnique;
					if (isGoal(goals, m.tile)) {
						const int32_t score = (m.unique && fu ? 1000 : 400) - cheb(bot, fs) * 10;
						if (score > bestScore) {
							bestScore = score;
							best = { true, m.unique && fu, level, fs, fv };
						}
					} else if (m.unique && std::none_of(visited.begin(), visited.end(), [&](const Pt &q) { return q.x == m.tile.x && q.y == m.tile.y; })) {
						visited.push_back(m.tile);
						next.push_back({ m.tile, fs, fv, fu });
					}
				}
			}
			if (best.found) {
				return best;
			}
			frontier.swap(next);
		}
		return {};
	}

	// ---- stage 3: the mark errand ---------------------------------------------------------------
	// The player's errand as the core stores it (CakeQuest.getBrutusErrand): asked Brutus ("help"),
	// carrying the mark (stepIsleArmed), the machines fed (bit i = city i in the order Carlin,
	// Thais, Edron, Darashia, Liberty Bay), the two rewards taken.
	inline constexpr int32_t MARK_CITIES = 5;
	struct Errand {
		bool started = false, armed = false, item = false, cupcake = false;
		uint8_t visited = 0;
	};
	inline int32_t markVisitedCount(uint8_t m) {
		int32_t n = 0;
		for (int32_t i = 0; i < MARK_CITIES; ++i) {
			n += (m >> i) & 1;
		}
		return n;
	}
	struct MarkNext {
		MarkGoal goal = MarkGoal::ISLE;
		int32_t city = -1; // MACHINE: which city's machine
	};
	// The next errand goal. All five fed: Brutus for whatever reward is still owed (or nothing until
	// he has come, officially: the errand may be done before he appears). Carrying the mark: the
	// machine of an unfed city with the shortest trip (etaSec[i], <0 = unknown, counted last). Else
	// back to the cake base. The core refuses a machine already fed and a machine without the mark,
	// so this order is the only one that counts.
	inline MarkNext markNext(const Errand &e, bool brutusActive, const int32_t* etaSec) {
		MarkNext n;
		if (markVisitedCount(e.visited) >= MARK_CITIES) {
			n.goal = (e.item && e.cupcake) ? MarkGoal::DONE : (brutusActive ? MarkGoal::BRUTUS : MarkGoal::WAIT_BRUTUS);
			return n;
		}
		if (!e.armed) {
			n.goal = MarkGoal::ISLE;
			return n;
		}
		int64_t best = INT64_MAX;
		for (int32_t i = 0; i < MARK_CITIES; ++i) {
			if ((e.visited >> i) & 1) {
				continue;
			}
			const int64_t eta = (etaSec && etaSec[i] >= 0) ? etaSec[i] : INT32_MAX;
			if (eta < best) {
				best = eta;
				n.city = i;
			}
		}
		n.goal = MarkGoal::MACHINE;
		return n;
	}

	} // namespace cake

	// ---- The Lightbearer (#52): which goal next -----------------------------------------------
	namespace lightbearer {
		inline constexpr int32_t BASINS = 10; // the core's basin list (events/lightbearer.lua BASINS), 1-based there
		inline constexpr int32_t URGENT_MIN = 60; // a basin with less than this left is lit before a closer one
		struct State {
			bool hasTorch = false; // a magical torch in the bot's inventory
			bool torchGiven = false; // Lucius already gave this character its one torch this occurrence
			uint16_t litMask = 0; // basins this character lit this occurrence (bit i = basin i+1)
			uint16_t reachMask = 0; // basins this bot goes to (authored legs, level, not skipped this run)
		};
		struct Next {
			LbGoal goal = LbGoal::DONE;
			int32_t basin = -1; // 0-based basin index for BASIN
		};
		inline int32_t bits(uint16_t m) {
			int32_t n = 0;
			for (int32_t i = 0; i < BASINS; ++i) {
				n += (m >> i) & 1;
			}
			return n;
		}
		// Nothing left = every reachable basin lit. No torch: Lucius, unless he already gave this
		// character its one torch (official transcript: "I can give you only one torch"). With a torch:
		// an urgent basin (least time left, < URGENT_MIN) first, else the shortest trip (eta < 0 =
		// unknown, counted last), ties to the one with less time left.
		inline Next next(const State &s, const int32_t* minutesLeft, const int32_t* etaSec) {
			Next n;
			const uint16_t todo = static_cast<uint16_t>(s.reachMask & ~s.litMask);
			if (todo == 0) {
				return n;
			}
			if (!s.hasTorch) {
				n.goal = s.torchGiven ? LbGoal::DONE : LbGoal::LUCIUS;
				return n;
			}
			int32_t urgent = -1, urgentLeft = INT32_MAX;
			int32_t best = -1;
			int64_t bestEta = INT64_MAX;
			int32_t bestLeft = INT32_MAX;
			for (int32_t i = 0; i < BASINS; ++i) {
				if (!((todo >> i) & 1)) {
					continue;
				}
				const int32_t left = minutesLeft ? minutesLeft[i] : 180;
				if (left < URGENT_MIN && left < urgentLeft) {
					urgentLeft = left;
					urgent = i;
				}
				const int64_t eta = (etaSec && etaSec[i] >= 0) ? etaSec[i] : INT32_MAX;
				if (eta < bestEta || (eta == bestEta && left < bestLeft)) {
					bestEta = eta;
					bestLeft = left;
					best = i;
				}
			}
			n.goal = LbGoal::BASIN;
			n.basin = urgent >= 0 ? urgent : best;
			return n;
		}
	} // namespace lightbearer

	// ---- Christmas (#59): the raid's wave window and the Santa pick ----------------------------
	namespace christmas {
		// christmas.lua spawns a raid's three waves at +0, +2 and +3 minutes (raidWaves). A city stays
		// raided while goblins live there, and for WAVE_GRACE_MS after the last one died while a later wave
		// may still come (EPISODE_MS after the raid started): a cleared first wave does not send the crowd
		// home two minutes before the second lands.
		inline constexpr int64_t WAVE_GRACE_MS = 90000;
		inline constexpr int64_t EPISODE_MS = 240000;
		inline bool cityRaided(int32_t live, int64_t episodeStartMs, int64_t lastLiveMs, int64_t nowMs) {
			if (live > 0) {
				return true;
			}
			return episodeStartMs != 0 && nowMs - lastLiveMs < WAVE_GRACE_MS && nowMs - episodeStartMs < EPISODE_MS;
		}
		// Which Santa Claus to visit: the one in the bot's own town (officially: "in or near each major town,
		// usually near the Depot"), else the shortest trip. present = the NPC is on the map; eta < 0 = unknown.
		struct SantaIn {
			bool present = false;
			bool ownTown = false;
			int32_t etaSec = -1;
		};
		inline int32_t pickSanta(const SantaIn* s, int32_t n) {
			int32_t best = -1;
			int64_t bestEta = INT64_MAX;
			for (int32_t i = 0; i < n; ++i) {
				if (!s[i].present) {
					continue;
				}
				if (s[i].ownTown) {
					return i;
				}
				const int64_t eta = s[i].etaSec >= 0 ? s[i].etaSec : INT32_MAX;
				if (eta < bestEta) {
					bestEta = eta;
					best = i;
				}
			}
			return best;
		}
	} // namespace christmas

	// ---- the six calendar events: pure helpers (no game headers, unit-tested) -------------
	// Spring into Life, Tibia Anniversary, Bewitched, Annual Autumn Vintage, The Colours of Magic, Demon's Lullaby. The
	// engine half is bot_event.cpp "Calendar events"; the events themselves are the core's Lua scripts in
	// data-global/scripts/annual_events/<event>/, read through the scheduler and their own KV.
	namespace cal {
		// A trip's cost in tiles: a floor away counts FLOOR_COST tiles (the stairs and the way to them; own default).
		inline constexpr int32_t FLOOR_COST = 25;
		inline int32_t tripCost(Pt a, Pt b) {
			return cheb(a, b) + FLOOR_COST * std::abs(a.z - b.z);
		}
		// The nearest open spot by tripCost; -1 when none is open.
		inline int32_t pickNearest(const Pt* pts, const bool* open, int32_t n, Pt here) {
			int32_t best = -1, bestCost = INT32_MAX;
			for (int32_t i = 0; i < n; ++i) {
				if (!open[i]) {
					continue;
				}
				const int32_t c = tripCost(pts[i], here);
				if (c < bestCost) {
					bestCost = c;
					best = i;
				}
			}
			return best;
		}
		// Spring into Life: the core's per-occurrence record `found` (spring_into_life.lua, a 70-character string,
		// '1' = this character used that nest). Another occurrence's record counts as nothing found.
		inline bool nestFound(const std::string &found, int32_t idx) {
			return idx >= 0 && idx < static_cast<int32_t>(found.size()) && found[static_cast<size_t>(idx)] == '1';
		}
		// A target to walk to (a Pinata Dragon): the nearest whose crowd (event bots already on it) is below maxCrowd,
		// else the nearest at all; dist < 0 = not a candidate. -1 when none.
		inline int32_t pickTarget(const int32_t* dist, const int32_t* crowd, int32_t n, int32_t maxCrowd) {
			int32_t best = -1, bestD = INT32_MAX, any = -1, anyD = INT32_MAX;
			for (int32_t i = 0; i < n; ++i) {
				if (dist[i] < 0) {
					continue;
				}
				if (dist[i] < anyD) {
					anyD = dist[i];
					any = i;
				}
				if (crowd[i] < maxCrowd && dist[i] < bestD) {
					bestD = dist[i];
					best = i;
				}
			}
			return best >= 0 ? best : any;
		}
		// The haul a bot brings from its hunts (bots do not pick loot up; the engine hands it the event's drop at the
		// join): lo..hi from a roll 0..99, uniform.
		inline int32_t haul(int32_t lo, int32_t hi, int32_t roll100) {
			if (hi <= lo) {
				return std::max(0, lo);
			}
			const int32_t r = std::clamp(roll100, 0, 99);
			return lo + (r * (hi - lo + 1)) / 100;
		}
		// Bewitched: what the cauldron still takes this phase (bewitched.lua: NEED per phase, result 0 = running).
		inline int32_t bewMissing(int32_t got, int32_t need, int32_t result) {
			return result == 0 ? std::max(0, need - got) : 0;
		}
		// Annual Autumn Vintage: the vat as the core mirrors it for bots (KV autumn_vintage/vatbot, written by the
		// fork-only hook data/scripts/bot_events/autumn_vintage.lua).
		enum class Vat : uint8_t { UNKNOWN,
			                       FILL,
			                       TREAD,
			                       PAUSE };
		enum class VatNeed : uint8_t { NONE,
			                           SUGAR,
			                           WATER,
			                           PESTS };
		inline Vat vatFrom(const std::string &s) {
			return s == "fill" ? Vat::FILL : (s == "tread" ? Vat::TREAD : (s == "pause" ? Vat::PAUSE : Vat::UNKNOWN));
		}
		inline VatNeed needFrom(const std::string &s) {
			return s == "sugar" ? VatNeed::SUGAR : (s == "water" ? VatNeed::WATER : (s == "pests" ? VatNeed::PESTS : VatNeed::NONE));
		}
		inline const char* vatName(Vat v) {
			static const char* n[] = { "unknown", "fill", "tread", "pause" };
			return n[static_cast<uint8_t>(v)];
		}
		inline const char* needName(VatNeed v) {
			static const char* n[] = { "none", "sugar", "water", "pests" };
			return n[static_cast<uint8_t>(v)];
		}
		// The vat tile to tread next: the roughest (lowest stage) near the bot; a tile another treader is heading to
		// counts CLAIM_COST tiles more, so the crowd spreads over the vat; a smooth tile is never picked. -1 = none.
		inline constexpr int32_t VAT_CLAIM_COST = 60;
		inline int32_t vatPick(const Pt* tiles, const uint8_t* stage, const bool* claimed, int32_t n, Pt here, uint8_t smooth) {
			int32_t best = -1, bestScore = INT32_MAX;
			for (int32_t i = 0; i < n; ++i) {
				if (stage[i] >= smooth) {
					continue;
				}
				const int32_t score = static_cast<int32_t>(stage[i]) * 6 + cheb(tiles[i], here) + (claimed[i] ? VAT_CLAIM_COST : 0);
				if (score < bestScore) {
					bestScore = score;
					best = i;
				}
			}
			return best;
		}
		// The Colours of Magic: red 0, yellow 1, blue 2 (colours_of_magic.lua COLOURS). The wizard two colours make:
		// 0 orange Furb (yellow + red), 1 green Fern (blue + yellow), 2 violet Feiz (red + blue); -1 for the same colour
		// or none.
		inline int32_t colourFrom(const std::string &s) {
			return s == "red" ? 0 : (s == "yellow" ? 1 : (s == "blue" ? 2 : -1));
		}
		inline const char* colourName(int32_t c) {
			static const char* n[] = { "red", "yellow", "blue" };
			return c >= 0 && c < 3 ? n[c] : "none";
		}
		inline int32_t mix(int32_t a, int32_t b) {
			if (a < 0 || b < 0 || a > 2 || b > 2 || a == b) {
				return -1;
			}
			const int32_t lo = std::min(a, b), hi = std::max(a, b);
			if (lo == 0 && hi == 1) {
				return 0; // orange
			}
			if (lo == 1 && hi == 2) {
				return 1; // green
			}
			return 2; // violet (red + blue)
		}
		inline const char* wizardName(int32_t w) {
			static const char* n[] = { "orange", "green", "violet" };
			return w >= 0 && w < 3 ? n[w] : "none";
		}
		// A marked character the bot may use its powder on (colours_of_magic.lua usedPowder.onUse).
		inline bool canTag(int32_t mine, int32_t theirs, bool theyJoined) {
			return !theyJoined && mix(mine, theirs) >= 0;
		}
		// Demon's Lullaby: what a bot does with the infant's wish (demons_lullaby.lua WISHES, 1-based). Every wish is a
		// player's errand (owner rule 2026-12-23: a bot that joins finishes the whole activity):
		//  - FEED / TOOL / CARRY: where the bot stands, with the food / tool / war drum a player carries or buys (the infant
		//    used on the food or the drum, the tool used on the infant);
		//  - PLACE_HERE: the sand round the Demon Mother;
		//  - PLACE: a far place (lava, the Venore ship, Draconia, Santa's house, snow): the bot travels there and uses the
		//    infant standing on it;
		//  - CREATURE: the infant used on a living creature (black sheep, a dragon, a fire devil, Emperor Kruzak);
		//  - MAP_ITEM / MAP_FEED: the infant used on a map item (a firefly, a beer cask) / on ripe wheat, one bite each;
		//  - KISS: the infant used on another Demon Infant, which a helper (another bot at the Demon Mother) puts down.
		// The far ones have their sites in bot_event.cpp (kDlWish).
		enum class WishPlan : uint8_t { NONE,
			                            PLACE_HERE,
			                            FEED,
			                            TOOL,
			                            CARRY,
			                            PLACE,
			                            CREATURE,
			                            MAP_ITEM,
			                            MAP_FEED,
			                            KISS };
		struct Wish {
			const char* key;
			WishPlan plan;
			uint16_t item; // the food / tool / carried item a bot uses, the map item it looks for (0 for a place / creature)
		};
		inline constexpr int32_t WISHES = 20;
		inline Wish wishOf(int32_t idx) {
			static const Wish w[WISHES] = {
				{ "ham", WishPlan::FEED, 3583 }, { "firefly", WishPlan::MAP_ITEM, 6490 }, { "worms", WishPlan::FEED, 3492 },
				{ "sheep", WishPlan::CREATURE, 0 }, { "cheese", WishPlan::FEED, 3120 }, { "stomach", WishPlan::TOOL, 3483 },
				{ "kissbaby", WishPlan::KISS, 0 }, { "kissdragon", WishPlan::CREATURE, 0 }, { "kissdevil", WishPlan::CREATURE, 0 },
				{ "lava", WishPlan::PLACE, 0 }, { "pacifier", WishPlan::TOOL, 3460 }, { "ship", WishPlan::PLACE, 0 },
				{ "draconia", WishPlan::PLACE, 0 }, { "emperor", WishPlan::CREATURE, 0 }, { "santa", WishPlan::PLACE, 0 },
				{ "beer", WishPlan::MAP_ITEM, 2520 }, { "drum", WishPlan::CARRY, 2966 }, { "sand", WishPlan::PLACE_HERE, 0 },
				{ "wheat", WishPlan::MAP_FEED, 3653 }, { "snow", WishPlan::PLACE, 0 },
			};
			return idx >= 1 && idx <= WISHES ? w[idx - 1] : Wish { "none", WishPlan::NONE, 0 };
		}
		inline int32_t wishIndex(const char* key) {
			for (int32_t i = 1; i <= WISHES; ++i) {
				if (std::string_view(wishOf(i).key) == key) {
					return i;
				}
			}
			return 0;
		}
		// Done where the bot stands (no trip): the food, the tools, the drum.
		inline bool wishOnTheSpot(WishPlan p) {
			return p == WishPlan::FEED || p == WishPlan::TOOL || p == WishPlan::CARRY;
		}
		// Done at the Demon Mother: the sand, a kiss (the helpers wait there).
		inline bool wishAtMother(WishPlan p) {
			return p == WishPlan::PLACE_HERE || p == WishPlan::KISS;
		}
		// A far wish: a trip to one of its sites.
		inline bool wishFar(WishPlan p) {
			return p == WishPlan::PLACE || p == WishPlan::CREATURE || p == WishPlan::MAP_ITEM || p == WishPlan::MAP_FEED;
		}
		inline const char* wishPlanName(WishPlan p) {
			static const char* n[] = { "none", "here", "feed", "tool", "carry", "place", "creature", "mapitem", "mapfeed", "kiss" };
			return n[static_cast<uint8_t>(p)];
		}
		// The infant's state for the join and the run (demons_lullaby.lua baby record + the item): NONE = no infant this
		// occurrence (go to the Demon Mother), SLEEPING (20 h after a wish), AWAKE (use it: hear a wish), WISH (a wish
		// open: fulfil it if a bot can), PLEASED (6 wishes: back to the mother), RETURNED (done).
		enum class Infant : uint8_t { NONE,
			                          SLEEPING,
			                          AWAKE,
			                          WISH,
			                          PLEASED,
			                          RETURNED,
			                          LOST };
		inline const char* infantName(Infant i) {
			static const char* n[] = { "none", "sleeping", "awake", "wish", "pleased", "returned", "lost" };
			return n[static_cast<uint8_t>(i)];
		}
		inline Infant infantState(bool got, bool returned, bool carried, int64_t sleepUntil, int32_t wish, int32_t points, int64_t nowTs, int32_t needed = 6) {
			if (returned) {
				return Infant::RETURNED;
			}
			if (!got) {
				return Infant::NONE;
			}
			if (!carried) {
				return Infant::LOST; // given, and no longer in the backpack (the core does not hand out a second one)
			}
			if (points >= needed) {
				return Infant::PLEASED;
			}
			if (sleepUntil > nowTs) {
				return Infant::SLEEPING;
			}
			return wish > 0 ? Infant::WISH : Infant::AWAKE;
		}
		// Something for the bot to do with its infant this run.
		inline bool infantWork(Infant s, int32_t wish) {
			switch (s) {
				case Infant::NONE:
				case Infant::AWAKE:
				case Infant::PLEASED:
					return true;
				case Infant::WISH:
					return wishOf(wish).plan != WishPlan::NONE;
				default:
					return false;
			}
		}
	} // namespace cal

	// ---- event table -------------------------------------------------------------------------
	struct EventSpec {
		EventId id;
		const char* title;
		Eligibility elig;
		int32_t cap; // most bots on this event at once (min'd with botEventMaxBots)
		int32_t weight; // share of the join chance when several events run at once
	};
	inline const std::array<EventSpec, 26> &eventTable() {
		static const std::array<EventSpec, 26> t { {
			// Premium, no level limit (officially: recommended 8). Bots below 8 still join stage 2.
			{ EventId::CAKE, "A Piece of Cake", { 8, 0, true, 0 }, 120, 100 },
			// The server's pumpkin hits hard (area -300..-400, melee 85, r7-8): level 80 AND 1000 max health,
			// so two area hits in a row never kill a bot (measured: a level 95 mage, 655 hp, fell to 19 hp).
			{ EventId::HALLOWEEN, "Halloween (The Mutated Pumpkin)", { 80, 0, false, 0, 1000 }, 40, 100 },
			// Grimvale Mini World Change: premium, recommended level 100. The surface holds a
			// handful of werecreatures at a time (grimvale_respawn_event.lua; debug arm: 1-2 alive), hence the small cap.
			{ EventId::FULL_MOON, "Full Moon (Grimvale)", { 100, 0, true, 0 }, 4, 100 },
			// Stampede Mini World Change: premium, recommended level 30 (no minimum). 16 Terrified
			// Elephants on the strip (mini_world_changes.lua, topped up every 20 min): half as many bots.
			{ EventId::STAMPEDE, "Stampede (Mini World Change)", { 30, 0, true, 0 }, 8, 100 },
			// Fury Gates Mini World Change: the gate takes premium promoted characters of level 60+
			// (fury_gates.lua); the official data recommends 140 (Hellhounds, Dragon Lords, Furies). The dungeon is
			// one cave of two floors, so a cap of 10.
			{ EventId::FURY_GATES, "Fury Gates (Mini World Change)", { 140, 0, true, 0, 0, true }, 10, 100 },
			// The Lightbearer: no level limit and partly free (recommended 20). Level 50 = the
			// easiest basin bots walk to (Drefia, necromancers); each basin has its own floor (bot_event.cpp).
			{ EventId::LIGHTBEARER, "The Lightbearer", { 50, 0, false, 0 }, 40, 100 },
			// Christmas, Grynch raid: harmless goblins (80 hp, never attack), free and premium cities
			// alike, no level limit. Level 8 keeps Rookgaard-level bots out. 75 goblins per raid: cap 40.
			{ EventId::GRYNCH, "Grynch raid (Christmas)", { 8, 0, false, 0 }, 40, 100 },
			// Christmas, Santa Claus: every character may ask once per occurrence, no level or premium rule.
			// Fifteen Santas, and a talk is short: a cap of 30 keeps a handful at each.
			{ EventId::SANTA, "Santa Claus (Christmas)", { 0, 0, false, 0 }, 30, 100 },
			// Winterlight Solstice: Percht Island is a premium hunt for level 80 of every vocation (the official data
			// "Percht Island", Infobox Hunt; the quest page: premium, recommended 100). The island's surface (z7)
			// holds 73 hostile creatures (28 Perchts, 33 Schiachs, 12 Baleful Bunnies): a cap of 12.
			{ EventId::WINTERLIGHT, "Winterlight Solstice (Percht Island)", { 80, 0, true, 0 }, 12, 100 },
			// Orcsoberfest Island: the tent teleport takes premium players only (orcsoberfest.lua). Cows (earth
			// wave to 135) and roast porks (fire beam to 100): level 40 (own default; the official data gives no level).
			// 25 hostile creatures on the hunting side: a cap of 10.
			{ EventId::ORCS_ISLAND, "Orcsoberfest Island", { 40, 0, true, 0 }, 10, 100 },
			// The Great Schnitzel Hunt: no level or premium rule (the cauldrons stand in free towns too), nothing
			// in the lair hits back; level 8 keeps Rookgaard out. 8 spawns, a grinder per young spawn: cap 16.
			{ EventId::ORCS_SCHNITZEL, "The Great Schnitzel Hunt (Orcsoberfest)", { 8, 0, false, 0 }, 16, 100 },
			// The Feeding Grounds: premium (the tent), 40 Orgers hitting to 125-170: level 80 (own default). Cap 12.
			{ EventId::ORCS_FEEDING, "The Feeding Grounds (Orcsoberfest)", { 80, 0, true, 0 }, 12, 100 },
			// The incarnations: the lowest portal is soul (20, Plains of Havoc: legs 2187/2188, #68 routes); each
			// portal's own range is checked at the pick (devo::pickPortal, verdict LEVEL). Five lairs: cap 30.
			{ EventId::DEVO_INCARNATION, "Rise of Devovorga (incarnations)", { 20, 0, false, 0 }, 30, 100 },
			// The reward room: the statue chest wants level 20 (devovorga.lua REWARD_CHESTS). Cap 20.
			{ EventId::DEVO_REWARD, "Rise of Devovorga (reward room)", { 20, 0, false, 0 }, 20, 100 },
			// Last Creep Standing: premium, no level; level 8. Six bots a round (lcs::ROUND_BOT_CAP, the core
			// takes no more: last_creep_standing.lua BOT_ROUND_CAP).
			// NIM_HEIST / PD_SCUM / PD_CREW have no row: Nimmersatt's Lair and A Pirate's Death are DISABLED (owner,
			// 2026-12-16: their maps); their strategies below stay unused until the events come back.
			{ EventId::LCS_ROUND, "Last Creep Standing (Kurik's round)", { 8, 0, true, 0 }, lcs::ROUND_BOT_CAP, 100 },
			// The island's minigames: premium (the tent), nothing hits back; level 8 keeps Rookgaard out. Five games, each
			// a single lane or a handful of casks / rods: a cap of 10 (own default; the contest needs 3 at once).
			{ EventId::ORCS_GAMES, "Orcsoberfest minigames", { 8, 0, true, 0 }, 10, 100 },
			// King Chuck's feast: the way in is the Feeding Grounds (premium, Orgers to 170: level 80 like orcs_feeding),
			// 1-5 players per feast (orcsoberfest_feast.lua FT.maxPlayers): a cap of 5, one bot team at a time.
			{ EventId::ORCS_FEAST, "King Chuck's feast (Orcsoberfest)", { 80, 0, true, 0 }, 5, 100 },
			// The girl: no level rule, the Vengoth surface has vampires and gloom wolves: level 50 (own
			// default). A greeting is short and the core counts one a minute: a cap of 4.
			{ EventId::DEVO_GIRL, "Rise of Devovorga (A Beautiful Girl)", { 50, 0, false, 0 }, 4, 100 },
			// Stage 3 in the lair: the official data gives no level; the same 160 as the power and hatred portals (own default).
			// Who may fight which foe is devo::lairRule. The chamber is 26 x 22: a cap of 20.
			{ EventId::DEVO_LAIR, "Rise of Devovorga (stage 3 lair)", { 160, 0, false, 0 }, 20, 100 },
			// The six calendar events. Levels and caps are own defaults unless noted.
			// Spring into Life: the nests are in town, free and premium alike (officially: no level); level 8 keeps Rookgaard
			// out. 70 nests in 14 towns, a walk and a use each: cap 30.
			{ EventId::SPRING_NESTS, "Spring into Life (hidden nests)", { 8, 0, false, 0 }, 30, 100 },
			// Anniversary party time: 73 Pinata Dragons (10000 hp, no attacks, speed 0) round Thais: cap 40.
			{ EventId::ANNI_PINATA, "Tibia Anniversary (party time)", { 8, 0, false, 0 }, 40, 100 },
			// The sewing table: rags from cyclopes, wolves, trolls, bears (level 20 hunts); a use each: cap 10.
			{ EventId::ANNI_RAGS, "Tibia Anniversary (sewing table)", { 20, 0, false, 0 }, 10, 100 },
			// Bewitched: premium (the Green Claw Swamp is premium land); the cauldron room is z12 under the swamp and the
			// raid room below holds 20-35 Bane Bringers and the Bane Lord: level 50. Cap 20.
			{ EventId::BEW_CAULDRON, "Bewitched (the witches' cauldron)", { 50, 0, true, 0 }, 20, 100 },
			// Autumn Vintage: the cellar is free to enter with 3 bunches (Emilie); the vat is 462 tiles: cap 30. Level 20
			// (the Berrypests have 500 hp and no attacks; the bunches come from level 20+ hunts).
			{ EventId::VINTAGE_CELLAR, "Annual Autumn Vintage (the cellar)", { 20, 0, false, 0 }, 30, 100 },
			// The Colours of Magic: the fans stand in Thais, Carlin and Venore; free. Envelopes drop from level 8+ prey.
			// Cap 30 (a crowd round each fan).
			{ EventId::COLOURS_TAG, "The Colours of Magic (powders)", { 8, 0, false, 0 }, 30, 100 },
			// Demon's Lullaby: the Demon Mother in the Jakundaf Desert, free, no level; level 20 for the desert
			// walk. Cap 20.
			{ EventId::LULLABY_INFANT, "Demon's Lullaby (the infant)", { 20, 0, false, 0 }, 20, 100 },
		} };
		return t;
	}
	inline const EventSpec* eventSpec(EventId e) {
		for (const auto &s : eventTable()) {
			if (s.id == e) {
				return &s;
			}
		}
		return nullptr;
	}

} // namespace botevent
