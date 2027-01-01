/**
 * Bot players - boss raids, the decision core.
 *
 * No game headers: a snapshot of the raid goes in, one order per member comes out, so every step can be tested without a
 * server. The engine half (bot_boss.cpp) fills the snapshot and carries the orders out.
 *
 *  - The director (Raid::step, a few times a second for the whole group) owns what has to be decided once: the phase, who is
 *    the main tank, how far the march has come, the common target, who heals whom, who stands where, who does the mechanic.
 *  - The strategies decide per member. A bot can walk, heal and hit in the same moment, so there are three channels; each has
 *    its own list of trigger nodes and the highest priority trigger wins. Every role has a base strategy, every boss adds or
 *    replaces nodes of it (a node with the same name replaces the base one).
 */
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace botboss {

	struct Pt {
		int32_t x = 0, y = 0, z = 0;
		constexpr bool operator==(const Pt &) const = default;
		constexpr bool set() const {
			return x != 0;
		}
	};
	/** Walking distance on open ground; another floor is far away. */
	inline constexpr int32_t FAR_AWAY = 9999;
	constexpr int32_t dist(Pt a, Pt b) {
		if (a.z != b.z) {
			return FAR_AWAY;
		}
		const int32_t dx = a.x > b.x ? a.x - b.x : b.x - a.x, dy = a.y > b.y ? a.y - b.y : b.y - a.y;
		return dx > dy ? dx : dy;
	}
	struct Box {
		int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0, z0 = 0, z1 = 0;
		constexpr bool has(Pt p) const {
			return p.x >= x0 && p.x <= x1 && p.y >= y0 && p.y <= y1 && p.z >= z0 && p.z <= z1;
		}
	};

	enum class Mech : uint8_t { CRYSTAL,
		                        WALL,
		                        VERSPEROTH,
		                        GEODE }; // warzones 4-6: 30 pieces of crystal into the geode
	enum class Boss : uint8_t { DEATHSTRIKE,
		                        GNOMEVIL,
		                        ABYSSADOR,
		                        BARON, // warzones 4-6
		                        COUNT,
		                        DUKE };
	inline constexpr int32_t BOSSES = 6;

	/** "HH:MM", local time. "0", "off" and everything that is not a time = never. */
	struct ClockTime {
		int32_t hour = -1, minute = -1;
		bool set() const {
			return hour >= 0;
		}
		static ClockTime parse(const std::string &text) {
			int h = -1, m = -1;
			char rest = 0;
			if (std::sscanf(text.c_str(), "%d:%d%c", &h, &m, &rest) != 2 || h < 0 || h > 23 || m < 0 || m > 59) {
				return {};
			}
			return { h, m };
		}
		/** This time on the day of `nowSec` (unix seconds), or `days` later. */
		int64_t on(int64_t nowSec, int32_t days = 0) const {
			const std::time_t t = static_cast<std::time_t>(nowSec);
			std::tm local = *std::localtime(&t);
			local.tm_mday += days;
			local.tm_hour = hour;
			local.tm_min = minute;
			local.tm_sec = 0;
			local.tm_isdst = -1;
			return static_cast<int64_t>(std::mktime(&local));
		}
	};
	/**
	 * Strikes once a day, and only if somebody was watching when the clock passed the time. Server off, still starting or the
	 * computer asleep at that moment = that day is gone, nothing is made up for later.
	 */
	struct DailyBell {
		static constexpr int64_t ASLEEP_SEC = 120; // no look for this long: nobody was watching
		int64_t seen = 0, struck = 0;

		bool look(ClockTime at, int64_t nowSec) {
			const int64_t before = seen;
			seen = nowSec;
			if (!at.set() || before == 0 || nowSec - before > ASLEEP_SEC) {
				return false;
			}
			// Yesterday's too: a look at 23:59:55 and the next one at 00:00:05.
			for (const int32_t day : { 0, -1 }) {
				const int64_t due = at.on(nowSec, day);
				if (before < due && due <= nowSec && due != struck) {
					struck = due;
					return true;
				}
			}
			return false;
		}
	};
	inline constexpr bool isDeep(Boss b) {
		return b >= Boss::BARON;
	}

	/** A crystal on the march that gives a piece for the geode: one try per member. */
	struct Mine {
		Pt at;
		int32_t node = 0; // the march halts here
		int32_t pct = 0; // chance
	};
	/** Whoever stands in `from` goes through this next. */
	struct Link {
		Box from;
		Pt through;
		const char* why = "";
	};

	struct Encounter {
		const char* name;
		const char* boss;
		Mech mech;
		Boss bossKind;
		Pt pad; // Alpha -> antechamber
		Box ante;
		Box landing; // the part of `ante` that lies behind the inner pad and so belongs to the field
		std::span<const Pt> anteWait;
		Pt inPad; // antechamber -> field
		Pt backPad; // field -> antechamber
		Pt outPad; // antechamber -> Alpha
		Box field; // from the pad to the boss room's portal
		Box foreign; // an ordinary cave inside `field`: not ours
		std::span<const Pt> route;
		std::span<const Pt> hold; // where the group stands at the end of the march
		std::span<const Pt> portalWait; // where it waits for the portal
		Pt trigger; // the crystal / the weeper's place / the dirt tile
		Pt portal; // field -> boss room
		Box room;
		Pt roomExit;
		Pt bossAt;
		Pt tankAt;
		std::span<const Pt> melee; // [0] is the main tank
		std::span<const Pt> heal;
		std::span<const Pt> shoot;
		std::span<const Pt> ringMelee {}, ringHeal {}, ringShoot {}; // round the trigger, when something has to be fought there
		Pt chest {};
		Box annex {}; // the room behind the boss room's exit, with a way out of its own
		Pt annexExit {};
		std::span<const Mine> mines {};
		int32_t carry = 0; // pieces to take along for the next warzone, which has fewer crystals on the way
		std::span<const Pt> feed {}; // next to the geode (the trigger) and to the portal: here two members put the pieces in
	};

	// ---- who ----------------------------------------------------------------------------------
	enum class Role : uint8_t { TANK,
		                        BLOCKER,
		                        MONK,
		                        HEALER,
		                        MAGE,
		                        PALADIN };
	inline constexpr int32_t ROLES = 6;
	inline const char* roleName(Role r) {
		static const char* n[] = { "tank", "blocker", "monk", "healer", "mage", "paladin" };
		return n[static_cast<uint8_t>(r)];
	}
	inline constexpr bool isMelee(Role r) {
		return r == Role::TANK || r == Role::BLOCKER || r == Role::MONK;
	}
	inline constexpr bool isKnight(Role r) {
		return r == Role::TANK || r == Role::BLOCKER;
	}
	/** 1 / 3 / 2 / 8 / 12 / 12 of 38; larger or smaller raids keep the shape (tank, two more knights and four healers at least). */
	inline std::array<int32_t, ROLES> composition(int32_t n) {
		std::array<int32_t, ROLES> c {};
		c[0] = 1;
		c[1] = std::max(2, (n * 3 + 19) / 38);
		c[2] = std::max(0, (n * 2 + 19) / 38);
		c[3] = std::max(4, (n * 8 + 19) / 38);
		const int32_t left = std::max(0, n - c[0] - c[1] - c[2] - c[3]);
		c[4] = (left + 1) / 2;
		c[5] = left / 2;
		return c;
	}

	// ---- what the director sees ---------------------------------------------------------------
	enum class FoeKind : uint8_t { MOB,
		                           BOSS,
		                           WEEPER, // Infected Weeper: the parasites' master
		                           PARASITE,
		                           VERSPEROTH,
		                           MINION,
		                           MATTER, // the Baron's: what is left of it after ten seconds heals him
		                           AGGRESSIVE, // Aggressive Matter
		                           LAVA, // two every 25 s, without end
		                           SLIME, // the Count's: he gets three new ones for every dead one, and it heals him
		                           BEAST, // the Count eats one a minute
		                           HEART, // the Duke cannot be hurt while one lives; after 20 s it turns into a BLOOD
		                           BLOOD };
	/** Whom everybody goes for first (the boss is 2); 0 = never. */
	inline constexpr int32_t worth(FoeKind k) {
		switch (k) {
			case FoeKind::MATTER:
			case FoeKind::HEART:
				return 6;
			case FoeKind::BLOOD:
				return 5;
			case FoeKind::AGGRESSIVE:
				return 4;
			case FoeKind::LAVA:
			case FoeKind::BEAST:
				return 3;
			case FoeKind::BOSS:
				return 2;
			case FoeKind::SLIME:
				return 0;
			default:
				return 1;
		}
	}
	struct Foe {
		uint32_t id = 0;
		FoeKind kind = FoeKind::MOB;
		Pt at;
		int32_t hpPct = 100;
		uint32_t aims = 0; // the member it attacks, 0 = nobody of ours
		bool seen = true; // false: invisible right now, `at` is the last known place
		bool immune = false; // cannot be hurt right now
	};
	/** Announced: everybody in the box is hit at `at`. */
	struct Hazard {
		Box box;
		int64_t at = 0;
	};
	struct Member {
		uint32_t id = 0;
		Role role = Role::MAGE;
		int32_t level = 0;
		Pt at;
		int32_t hpPct = 100;
		int32_t mpPct = 100;
		bool tauntReady = false; // challenge can be cast now
		bool massReady = false; // the group heal can be cast now
		bool tagged = false; // has hurt the current boss (the reward goes to whoever did)
		uint8_t chests = 0; // reward chests waiting for this bot (bit per encounter)
		Pt homePad; // the Gnomebase pad to its own city; unset: it lives where the way home begins
		int32_t pieces = 0; // for the geode
		uint8_t canMine = 0; // crystals it has not tried yet (bit per mine of the current warzone)
		int32_t shield = 0; // what is left of the magic shield
		bool shieldReady = false;
	};
	struct Snap {
		int64_t now = 0;
		std::vector<Member> members; // awake and inside (from the entrance pad on)
		int32_t travelling = 0; // called and still on the way
		std::vector<Foe> foes; // near any member
		bool triggered = false; // the mechanic runs (crystal charging, Versperoth fought); also when somebody else started it
		bool triggerReady = true; // it can be started
		bool portalOpen = false;
		bool locked = false; // another team was here: the boss room stays shut for half an hour after its boss came
		int32_t wall = 0; // warzone 2: 0..2 = how often it cracked, 3 = open
		bool bossKilled = false;
		int32_t given = 0; // pieces in the geode
		std::array<int32_t, 2> lying {}; // pieces on the two feeders' tiles
		std::vector<Hazard> hazards;
		std::function<bool(Pt)> free; // walkable ground, creatures not counted; empty = everything is
		bool isFree(Pt p) const {
			return !free || free(p);
		}
		const Member* find(uint32_t id) const {
			for (const auto &m : members) {
				if (m.id == id) {
					return &m;
				}
			}
			return nullptr;
		}
		const Foe* foe(uint32_t id) const {
			for (const auto &f : foes) {
				if (f.id == id) {
					return &f;
				}
			}
			return nullptr;
		}
	};

	// ---- what comes out ------------------------------------------------------------------------
	enum class Go : uint8_t { HOLD,
		                      WALK, // to within `slack` of `at`
		                      THROUGH, // next to `at`, then onto it (a pad, a portal, the dirt tile)
		                      USE, // next to `at`, then use what lies there
		                      GONE }; // it is home, the raid lets it go
	enum class Aid : uint8_t { NONE,
		                       TAUNT,
		                       HEAL_ONE,
		                       HEAL_MANY,
		                       SHIELD, // the magic shield
		                       GIVE, // throw a piece onto `aidAt`
		                       FEED }; // put a piece from `aidAt` (its own tile) or from its pack into the geode
	enum class Hit : uint8_t { NONE,
		                       TARGET, // this foe
		                       GROUND }; // an area spell or rune on `area` (the foe itself cannot be seen)
	struct Order {
		Go go = Go::HOLD;
		Pt at;
		int32_t slack = 0;
		Pt own {}; // the tile it is meant to stand on in the end
		const char* goWhy = "hold";
		bool rush = false; // no queueing behind each other: it is about to be hit
		Aid aid = Aid::NONE;
		uint32_t aidWho = 0;
		Pt aidAt {};
		const char* aidWhy = "";
		Hit hit = Hit::NONE;
		uint32_t foe = 0;
		Pt area {};
		bool noArea = false; // single-target spells only
		bool noFire = false; // fire heals what is here
		const char* hitWhy = "";
	};

	enum class Phase : uint8_t { GATHER, // in Alpha
		                         ENTER, // through the pad, forming up in the antechamber
		                         MARCH,
		                         TRIGGER, // the mechanic that opens the boss room
		                         PORTAL, // it is open: everybody through
		                         SETUP, // in the room, before the boss is there
		                         FIGHT,
		                         LEAVE, // the boss is dead (or lost): back to Alpha (not OUT: a Windows macro)
		                         BACK, // the warzone is skipped: walk back
		                         HOME, // chests, then every bot through the pad of its city
		                         DONE };
	inline const char* phaseName(Phase p) {
		static const char* n[] = { "gather", "enter", "march", "trigger", "portal", "setup", "fight", "out", "back", "home", "done" };
		return n[static_cast<uint8_t>(p)];
	}
	enum class Region : uint8_t { OUTSIDE,
		                          BASE,
		                          ALPHA,
		                          ANTE,
		                          FIELD,
		                          ROOM };
	inline const char* regionName(Region r) {
		static const char* n[] = { "outside", "base", "alpha", "ante", "field", "room" };
		return n[static_cast<uint8_t>(r)];
	}

	/** The places all encounters share. */
	struct Hub {
		Box base, alpha;
		Pt alphaExit; // Alpha -> base
		std::span<const Pt> wait; // in Alpha
		std::span<const Encounter> encounters;
		std::span<const Link> in, home; // through the base to Alpha, and back to the pads of the cities
		Box street {}; // public ground on the way: part of the base, but nobody has to be fetched from there
		// The deep plan:
		bool open = false; // Alpha is one open cave, and the antechamber the ground in front of the entrance
		bool marchBack = false; // the way back is a march too
		bool noFire = false;
	};
	struct Where {
		Region region = Region::OUTSIDE;
		int32_t wz = -1;
	};
	inline Where whereIs(const Hub &h, Pt p) {
		for (size_t i = 0; i < h.encounters.size(); ++i) {
			if (h.encounters[i].landing.has(p)) {
				return { Region::FIELD, static_cast<int32_t>(i) };
			}
			if (h.encounters[i].ante.has(p)) {
				return { Region::ANTE, static_cast<int32_t>(i) };
			}
			if (h.encounters[i].room.has(p) || h.encounters[i].annex.has(p)) {
				return { Region::ROOM, static_cast<int32_t>(i) };
			}
		}
		if (h.alpha.has(p)) {
			return { Region::ALPHA, -1 };
		}
		if (h.base.has(p) || h.street.has(p)) {
			return { Region::BASE, -1 };
		}
		for (size_t i = 0; i < h.encounters.size(); ++i) {
			if (h.encounters[i].field.has(p) && !h.encounters[i].foreign.has(p)) {
				return { Region::FIELD, static_cast<int32_t>(i) };
			}
		}
		return {};
	}

	// ---- the numbers --------------------------------------------------------------------------
	struct Tuning {
		int32_t minStart = 30; // a full start
		int32_t minStartLate = 24; // after the gather deadline
		int32_t minGoOn = 16; // for the next warzone
		int64_t gatherMs = 12 * 60'000;
		int64_t formMs = 75'000, formCapMs = 120'000;
		int64_t nodeMs = 8'000, marchCapMs = 300'000;
		int32_t lostTiles = 25;
		int32_t queue = 8, chestQueue = 6; // how many walk to the same pad or chest at a time
		int64_t lostMs = 20'000;
		int64_t startTriesMs = 90'000; // the mechanic did not start
		int64_t crystalPortalMs = 185'000, crystalGiveUpMs = 225'000;
		int64_t wallCapMs = 540'000, wallWaitWeeperMs = 200'000, wallOffMs = 4'000, wallFetchMs = 40'000; // a dead weeper is back after 90 to 180 s
		int64_t versCapMs = 300'000;
		int64_t portalMs = 62'000, wallClearMs = 50'000;
		int64_t bossWaitMs = 130'000, fightCapMs = 600'000;
		int32_t fightMin = 6;
		int64_t outMs = 60'000, backMs = 240'000, homeMs = 300'000;
		int64_t enterGapMs = 5'000;
		// the deep plan
		int32_t pieces = 30, piecesSpare = 2;
		int64_t mineMs = 60'000, deepMarchMs = 480'000, deepBackMs = 480'000;
		int64_t lastPieceMs = 40'000, fewPiecesMs = 20'000, geodeMs = 150'000;
		int64_t geodePortalMs = 9'000, tankFirstMs = 6'000;
		int32_t shieldMin = 1'500;
	};

	// ---- the group's memory -------------------------------------------------------------------
	struct Mem {
		int32_t order = 0; // fixed number in the raid: which waiting place
		int32_t node = -1; // progress on the current route
		int32_t slot = -1; // index in the list of its role for the current warzone
		bool lost = false; // left behind: back to Alpha, in again at the next warzone
		int64_t behindAt = 0;
		Pt plug {}; // warzone 2: the tile it closes
	};
	struct Result {
		bool tried = false, triggered = false, room = false, killed = false;
		const char* why = "";
		int64_t ms = 0;
	};

	struct Raid;
	/** One member's view, filled by the director for the strategies. */
	struct Ctx {
		const Snap* s = nullptr;
		const Raid* r = nullptr;
		const Hub* h = nullptr;
		const Encounter* e = nullptr; // the current warzone, or the one the member stands in
		const Member* m = nullptr;
		Where w;
		Phase phase = Phase::GATHER;
		bool here = false; // in the current warzone (antechamber, field or room of it)
		Order travel; // the way to where the phase wants the member; go == HOLD: it is there
		Pt place; // where it stands when nothing else calls
		int32_t slack = 0;
		const Foe* boss = nullptr; // the boss, Versperoth, or the weeper once the wall is open
		const Foe* focus = nullptr; // the common target
		const Foe* nearest = nullptr; // the closest foe to this member
		const Foe* parasite = nullptr; // one that may be killed (at the wall)
		const Foe* intruder = nullptr; // any other monster there: it stands in the way
		uint32_t ward = 0; // whom to heal
		bool wardIsTank = false;
		bool mass = false;
		bool user = false; // does the mechanic
		bool plug = false;
		bool wallQuiet = false; // warzone 2: nobody may hurt the weeper, no area spells
		bool lastGround = false; // the boss is hidden: `boss->at` is the last place
		const Mine* mine = nullptr; // a crystal it should try now
		int32_t feeder = -1; // which of the two
		bool feeds = false;
		Pt gives {}; // throws a piece there
	};

	using When = bool (*)(const Ctx &);
	using Make = void (*)(const Ctx &, Order &);
	struct Node {
		const char* name;
		uint16_t prio;
		When when;
		Make make;
	};
	struct Strategy {
		std::vector<Node> move, aid, hit;
	};

	/** The base list plus the boss's nodes; a node of the same name replaces the base one. */
	inline std::vector<Node> merged(const std::vector<Node> &base, const std::vector<Node> &extra) {
		std::vector<Node> out = extra;
		for (const auto &b : base) {
			if (std::none_of(extra.begin(), extra.end(), [&](const Node &e) { return std::strcmp(e.name, b.name) == 0; })) {
				out.push_back(b);
			}
		}
		std::stable_sort(out.begin(), out.end(), [](const Node &a, const Node &b) { return a.prio > b.prio; });
		return out;
	}

	// ---- geometry -----------------------------------------------------------------------------
	/** Is p in the way of something shot from `from` through `to` (waves and beams widen by one every three tiles)? */
	inline bool onLine(Pt from, Pt to, Pt p, int32_t reach = 8, bool wide = false) {
		const int32_t d = dist(from, p);
		if (d == 0 || d > reach) {
			return false;
		}
		const auto half = [&](int32_t along) { return wide ? (along + 3) / 4 : along / 3; };
		const int32_t dx = to.x - from.x, dy = to.y - from.y;
		if (std::abs(dx) >= std::abs(dy)) { // it turns to the longer axis
			const int32_t s = dx >= 0 ? 1 : -1;
			const int32_t along = (p.x - from.x) * s;
			return along > 0 && std::abs(p.y - from.y) <= half(along);
		}
		const int32_t s = dy >= 0 ? 1 : -1;
		const int32_t along = (p.y - from.y) * s;
		return along > 0 && std::abs(p.x - from.x) <= half(along);
	}
	/** Inside what the server calls an area of radius 8: a diamond, six tiles along the axes. */
	inline constexpr bool inBurst(Pt boss, Pt p) {
		constexpr int32_t HALF[] = { 6, 5, 5, 4, 3, 2, 0 };
		const int32_t dx = p.x > boss.x ? p.x - boss.x : boss.x - p.x, dy = p.y > boss.y ? p.y - boss.y : boss.y - p.y;
		return p.z == boss.z && dy <= 6 && dx <= HALF[dy];
	}
	inline constexpr std::array<Pt, 8> RING { { { -1, -1, 0 }, { 0, -1, 0 }, { 1, -1, 0 }, { -1, 0, 0 }, { 1, 0, 0 }, { -1, 1, 0 }, { 0, 1, 0 }, { 1, 1, 0 } } };

	namespace wall { // warzone 2, the only mechanic that needs exact tiles
		inline constexpr int32_t X = 33098, KILL_X = 33097, Y0 = 31976, Y1 = 31979, Z = 11;
		inline constexpr Pt HOME { 33096, 31977, Z }; // where the weeper lives
		inline constexpr Pt PULL_AT { 33097, 31978, Z };
		inline constexpr Pt SIDE { 33096, 31978, Z }; // the tank's place while the weeper stands south in the column
		inline constexpr int32_t STRAY = 20; // as far as the waiting group; the next weeper lives 39 tiles away
		inline constexpr int32_t LEASH = 3; // how far the tank walks ahead of the weeper
		inline constexpr Pt EXTRA { 33096, 31979, Z }; // a parasite can sidestep out of the column here
		inline constexpr Pt HEAL[] = { { 33090, 31977, Z }, { 33090, 31978, Z }, { 33089, 31979, Z }, { 33089, 31978, Z }, { 33088, 31979, Z }, { 33088, 31978, Z } };
		inline constexpr Pt SHOOT[] = { { 33092, 31978, Z }, { 33092, 31977, Z }, { 33091, 31979, Z } };
		/** A parasite has to die here. */
		inline constexpr bool killColumn(Pt p) {
			return p.x == KILL_X && p.y >= Y0 && p.y <= Y1 && p.z == Z;
		}
		/** Free ground west of the wall (from the map). */
		inline constexpr bool ground(Pt p) {
			if (p.z != Z) {
				return false;
			}
			switch (p.y) {
				case 31975:
					return p.x == 33094 || p.x == 33095;
				case 31976:
					return p.x >= 33091 && p.x <= 33097;
				case 31977:
					return p.x >= 33090 && p.x <= 33097;
				case 31978:
					return p.x >= 33076 && p.x <= 33097;
				case 31979:
					return p.x >= 33083 && p.x <= 33097;
				default:
					return false;
			}
		}
		/** The weeper is close enough to the wall: what it summons can land in the column. */
		inline constexpr bool atWall(Pt weeper) {
			return weeper.z == Z && (weeper.x == KILL_X - 1 || weeper.x == KILL_X) && weeper.y >= Y0 && weeper.y <= Y1;
		}
		/**
		 * Where the tank holds the weeper. With the weeper in the south corner of the column, PULL_AT is the only tile next to
		 * it where a parasite counts: the tank on it means no parasite at all. He takes one of the closed tiles instead.
		 */
		inline constexpr Pt tankStand(Pt weeper, Pt tankAt) {
			const bool south = weeper.z == Z && weeper.x == KILL_X && weeper.y >= PULL_AT.y && weeper.y <= Y1;
			const bool stays = tankAt == SIDE && weeper.z == Z && weeper.x == KILL_X && dist(weeper, SIDE) <= 1;
			return south || stays ? SIDE : PULL_AT;
		}
		/** Tiles to close so that a summon has only the column left: a summon takes a free tile next to its master. */
		inline std::vector<Pt> plugTiles(Pt weeper) {
			std::vector<Pt> out;
			for (const Pt o : RING) {
				const Pt p { weeper.x + o.x, weeper.y + o.y, weeper.z };
				if (ground(p) && !killColumn(p)) {
					out.push_back(p);
				}
			}
			if (EXTRA != weeper && std::find(out.begin(), out.end(), EXTRA) == out.end()) {
				out.push_back(EXTRA);
			}
			return out;
		}
	} // namespace wall

	// ---- the strategies -----------------------------------------------------------------------
	const Strategy &strategyOf(Role role, Boss boss, bool atBoss);

	struct Raid {
		Hub hub;
		Tuning t;
		Phase phase = Phase::GATHER;
		int32_t wz = 0;
		uint32_t todo = ~0u; // which warzones (bit per encounter)
		int64_t since = 0; // of the phase
		int64_t started = 0;
		std::map<uint32_t, Mem> mem;
		std::array<Result, 8> results {};
		uint32_t tank = 0;
		int32_t front = 0;
		int64_t frontAt = 0;
		int64_t mechAt = 0; // the mechanic was seen running
		int64_t openAt = 0; // the portal was seen open
		int64_t bossSeenAt = 0;
		int64_t weeperAt = 0; // last seen
		int64_t atWallAt = 0; // last seen at the wall
		int64_t offWallAt = 0; // away from the wall since
		bool cull = false; // the weeper does not come back to the wall: kill it, the next one appears there
		uint32_t user = 0;
		int32_t userTries = 0;
		int64_t userAt = 0;
		uint32_t focus = 0;
		bool plugged = false;
		std::map<uint32_t, uint32_t> ward; // healer -> whom
		std::vector<uint32_t> duty; // the two healers of the tank
		std::map<uint32_t, Pt> seat; // on the march: the own tile in the formation round the main tank
		int32_t seatFront = -1;
		int64_t seatAt = 0;
		mutable std::vector<Pt> claimed; // this step: the tiles next to a target that a fighter walks to
		// warzones 4-6
		uint32_t mined = 0; // crystals that are done (bit per mine)
		int32_t mining = -1;
		int64_t miningAt = 0;
		std::array<uint32_t, 2> feeder {};
		std::map<uint32_t, int32_t> lane; // in front of the portal
		std::set<uint32_t> givers;
		int64_t lastPieceAt = 0, fewAt = 0;
		bool lastPiece = false; // everybody is ready: the 30th may go in
		std::vector<Pt> reversed; // the march, on the way back
		bool backOpen = false; // that march is over: everybody through the pad
		int64_t backOpenAt = 0;
		/** Open hub: how many steps every tile is from one place. Thousands of tiles, so it grows a piece per step of the raid. */
		struct Ground {
			std::unordered_map<int64_t, int32_t> steps; // BLOCKED: nobody can stand there
			std::vector<std::pair<Pt, int32_t>> order; // closest first
			size_t next = 0;
			int64_t grownAt = -1;
			bool done = false;
		};
		static constexpr int32_t BLOCKED = 1 << 30;
		std::map<std::tuple<int32_t, int32_t, int32_t>, Ground> grounds;
		std::map<uint32_t, Order> orders;
		std::vector<std::string> log; // one line per decision of the director; the engine prints and clears it

		const Encounter &enc() const {
			return hub.encounters[static_cast<size_t>(std::clamp<int32_t>(wz, 0, static_cast<int32_t>(hub.encounters.size()) - 1))];
		}
		bool inWarzone() const {
			return phase >= Phase::ENTER && phase <= (hub.marchBack ? Phase::BACK : Phase::FIGHT);
		}
		/** The group walks in formation. */
		bool marching() const {
			return phase == Phase::MARCH || (phase == Phase::BACK && hub.marchBack && !backOpen);
		}
		/** The route in the direction the group walks it. */
		std::span<const Pt> way(int32_t w) const {
			return phase == Phase::BACK && hub.marchBack && w == wz ? std::span<const Pt>(reversed) : hub.encounters[static_cast<size_t>(w)].route;
		}
		Result &result() {
			return results[static_cast<size_t>(wz)];
		}

		void begin(const Hub &h, const Tuning &tune, int64_t now, uint32_t which = ~0u) {
			hub = h;
			t = tune;
			since = started = now;
			phase = Phase::GATHER;
			todo = which;
			wz = std::max(0, after(-1));
		}
		/** The next warzone to do, -1: none. */
		int32_t after(int32_t w) const {
			for (int32_t i = w + 1; i < static_cast<int32_t>(hub.encounters.size()); ++i) {
				if ((todo >> i) & 1) {
					return i;
				}
			}
			return -1;
		}

		const std::map<uint32_t, Order> &step(const Snap &s) {
			track(s);
			if (hub.open) {
				surveyHub(s);
			}
			director(s);
			pickFocus(s);
			assignHeals(s);
			if (phase == Phase::TRIGGER && enc().mech == Mech::WALL) {
				assignPlugs(s);
			}
			if (marching()) {
				formation(s);
			}
			claimed.clear();
			orders.clear();
			for (const auto &m : s.members) {
				orders[m.id] = decide(s, m);
			}
			queues(s);
			return orders;
		}

		// ---- the director ----
		void say(const std::string &line) {
			log.push_back(line);
		}
		void go(Phase p, int64_t now, const char* why) {
			say(std::string("phase ") + phaseName(phase) + " -> " + phaseName(p) + " (" + why + ") after " + std::to_string((now - since) / 1000) + "s, " + enc().name);
			phase = p;
			since = now;
			if (p == Phase::ENTER) {
				front = 0;
				mechAt = openAt = bossSeenAt = weeperAt = atWallAt = offWallAt = 0;
				cull = false;
				user = 0;
				userTries = 0;
				focus = 0;
				plugged = false;
				result() = Result { .tried = true, .why = "running", .ms = now };
				for (auto &[id, m] : mem) {
					m.node = -1;
					m.slot = -1;
					m.lost = false;
					m.plug = {};
					m.behindAt = 0;
				}
				mined = 0;
				mining = -1;
				miningAt = 0;
				feeder = {};
				lane.clear();
				givers.clear();
				lastPieceAt = fewAt = backOpenAt = 0;
				lastPiece = backOpen = false;
			}
			if (p == Phase::BACK && hub.marchBack) {
				const int32_t last = static_cast<int32_t>(enc().route.size()) - 1;
				const auto it = mem.find(tank);
				front = it != mem.end() && it->second.node >= 0 ? last - it->second.node : 0;
				reversed.assign(enc().route.rbegin(), enc().route.rend());
				backOpen = false;
				mining = -1;
				for (auto &[id, m] : mem) {
					m.node = -1;
					m.lost = false;
					m.behindAt = 0;
				}
			}
			if (p == Phase::MARCH || p == Phase::BACK) {
				frontAt = now;
				seat.clear();
				seatFront = -1;
			}
		}
		int32_t count(const Snap &s, Region r, int32_t w = -1) const {
			int32_t n = 0;
			for (const auto &m : s.members) {
				const Where p = whereIs(hub, m.at);
				n += p.region == r && (w < 0 || p.wz == w) && !isLost(m.id) ? 1 : 0;
			}
			return n;
		}
		int32_t fit(const Snap &s) const {
			return static_cast<int32_t>(std::count_if(s.members.begin(), s.members.end(), [&](const Member &m) { return !isLost(m.id); }));
		}
		bool isLost(uint32_t id) const {
			const auto it = mem.find(id);
			return it != mem.end() && it->second.lost;
		}
		int32_t countRole(const Snap &s, bool (*is)(Role)) const {
			return static_cast<int32_t>(std::count_if(s.members.begin(), s.members.end(), [&](const Member &m) { return is(m.role) && !isLost(m.id); }));
		}
		bool floorHolds(const Snap &s, int32_t knights, int32_t healers) const {
			return countRole(s, isKnight) >= knights && countRole(s, [](Role r) { return r == Role::HEALER; }) >= healers;
		}

		void track(const Snap &s) {
			for (const auto &m : s.members) {
				auto [it, fresh] = mem.try_emplace(m.id);
				Mem &mm = it->second;
				if (fresh) {
					mm.order = static_cast<int32_t>(mem.size()) - 1;
				}
				const Where w = whereIs(hub, m.at);
				if (w.region != Region::FIELD) {
					mm.node = -1;
					continue;
				}
				const auto route = way(w.wz);
				const int32_t n = static_cast<int32_t>(route.size());
				// The routes pass close to themselves on the other side of a rock, so only the nodes around the last known one count.
				// Straight after a pad (or after the way was lost) every node does.
				const bool back = w.wz != wz || (!(phase == Phase::BACK && hub.marchBack) && (phase >= Phase::BACK || phase == Phase::LEAVE || isLost(m.id)));
				// Nobody is ahead of the tank, so where the march passes the same place twice (a detour to a crystal) it is not yet the second time.
				const int32_t most = !back && marching() && !isLost(m.id) ? std::clamp(front + 1, std::max(0, mm.node), n - 1) : n - 1;
				int32_t lo = back ? mm.node - 2 : mm.node, hi = mm.node + 5, best = -1, bestD = FAR_AWAY;
				for (int32_t pass = 0; pass < 2 && (best < 0 || bestD > 12); ++pass) {
					if (mm.node < 0 || pass == 1) {
						lo = 0;
						hi = most;
						best = -1;
						bestD = FAR_AWAY;
					}
					for (int32_t i = std::max(0, lo); i <= std::min(most, hi); ++i) {
						const int32_t d = dist(m.at, route[static_cast<size_t>(i)]);
						if (d < bestD || (d == bestD && phase == Phase::BACK)) {
							best = i;
							bestD = d;
						}
					}
				}
				// Only onwards in its direction: between two nodes the closest one changes with every step, and with it the way.
				best = std::max(0, best);
				mm.node = mm.node < 0 ? best : back ? std::min(mm.node, best) : std::max(mm.node, best);
				// Into a side passage and out again: the way back passes right beside the way in. What it stands next to is behind it,
				// or it would wait there for good: the next order is as close as an order asks for.
				for (int32_t i = mm.node + 1; !back && i <= std::min(most, mm.node + 2); ++i) {
					if (dist(m.at, route[static_cast<size_t>(i)]) <= 2) {
						mm.node = i;
					}
				}
			}
			// The main tank: the strongest knight; when it is gone the next one takes over. While they gather a blocker
			// that came first gives way to the knight that was called for it.
			const Member* cur = s.find(tank);
			if (cur == nullptr || isLost(tank) || (phase == Phase::GATHER && cur->role != Role::TANK)) {
				const Member* best = nullptr;
				for (const auto &m : s.members) {
					if (isKnight(m.role) && !isLost(m.id) && (best == nullptr || (m.role == Role::TANK) > (best->role == Role::TANK) || (m.role == best->role && m.level > best->level))) {
						best = &m;
					}
				}
				const uint32_t next = best != nullptr ? best->id : 0;
				if (next != tank) {
					say("main tank " + std::to_string(tank) + " -> " + std::to_string(next));
					if (const auto o = mem.find(tank), n = mem.find(next); o != mem.end() && n != mem.end()) {
						n->second.slot = o->second.slot;
					}
					tank = next;
				}
			}
		}

		const Member* tankOf(const Snap &s) const {
			return s.find(tank);
		}
		const Foe* foeOf(const Snap &s, FoeKind k, Pt nearTo = {}) const {
			const Foe* best = nullptr;
			for (const auto &f : s.foes) {
				if (f.kind == k && (best == nullptr || dist(f.at, nearTo) < dist(best->at, nearTo))) {
					best = &f;
				}
			}
			return best;
		}

		void skip(const Snap &s, const char* why) {
			result().why = why;
			result().ms = s.now - result().ms;
			go(count(s, Region::FIELD, wz) > 0 ? Phase::BACK : Phase::LEAVE, s.now, why);
		}
		void finish(const Snap &s, bool killed, const char* why) {
			result().killed = killed;
			result().why = why;
			result().ms = s.now - result().ms;
			go(Phase::LEAVE, s.now, why);
		}
		void nextWarzone(const Snap &s, const char* why) {
			if (after(wz) < 0) {
				go(Phase::HOME, s.now, why);
			} else if (static_cast<int32_t>(s.members.size()) < t.minGoOn || !floorHolds(s, 1, 2)) {
				go(Phase::HOME, s.now, "too few left");
			} else {
				wz = after(wz);
				go(Phase::ENTER, s.now, why);
			}
		}

		void director(const Snap &s) {
			const int64_t now = s.now, held = now - since;
			if (s.locked && (phase == Phase::ENTER || phase == Phase::MARCH || phase == Phase::TRIGGER)) {
				skip(s, "locked, another team was here"); // our own boss comes, and locks, only after these phases
				return;
			}
			switch (phase) {
				case Phase::GATHER: {
					const int32_t ready = count(s, Region::ALPHA);
					const bool floor = floorHolds(s, 3, 4);
					if (ready >= t.minStart && s.travelling == 0 && ready >= fit(s) && floor) {
						go(Phase::ENTER, now, "everybody is here");
					} else if (held >= t.gatherMs) {
						if (ready >= t.minStartLate && floor) {
							go(Phase::ENTER, now, "deadline, enough are here");
						} else {
							go(Phase::HOME, now, "too few came");
						}
					}
					break;
				}
				case Phase::ENTER: {
					const int32_t in = count(s, Region::ANTE, wz) + count(s, Region::FIELD, wz), all = std::max(1, fit(s));
					if (in * 100 >= all * 90 || (held >= t.formMs && in * 100 >= all * 60) || (held >= t.formCapMs && in >= t.fightMin)) {
						go(Phase::MARCH, now, "formed up");
					} else if (held >= 2 * t.formCapMs) {
						skip(s, "nobody got in");
					}
					break;
				}
				case Phase::MARCH:
					march(s);
					break;
				case Phase::TRIGGER:
					trigger(s);
					break;
				case Phase::PORTAL: {
					const int32_t left = count(s, Region::FIELD, wz);
					if (left == 0 || !s.portalOpen || held >= (enc().mech == Mech::GEODE ? t.geodePortalMs : t.portalMs)) {
						const int32_t in = count(s, Region::ROOM, wz);
						result().room = in > 0;
						say("portal: " + std::to_string(in) + " in, " + std::to_string(left) + " left outside");
						if (in < t.fightMin) {
							skip(s, "missed the portal");
						} else {
							go(Phase::SETUP, now, left == 0 ? "everybody is in" : "it closed");
						}
					}
					break;
				}
				case Phase::SETUP:
				case Phase::FIGHT: {
					if (s.bossKilled) {
						finish(s, true, "boss killed");
						break;
					}
					if (count(s, Region::ROOM, wz) < (phase == Phase::FIGHT ? t.fightMin : 1)) {
						finish(s, false, "beaten");
						break;
					}
					const Foe* b = foeOf(s, FoeKind::BOSS, enc().bossAt);
					if (phase == Phase::SETUP) {
						if (b != nullptr) {
							bossSeenAt = now;
							go(Phase::FIGHT, now, "the boss is here");
						} else if (held >= t.bossWaitMs) {
							finish(s, false, "the boss never came");
						}
					} else if (held >= t.fightCapMs) {
						finish(s, false, "took too long");
					}
					break;
				}
				case Phase::LEAVE:
				case Phase::BACK: {
					if (hub.marchBack) {
						leaveDeep(s);
						break;
					}
					const int32_t inside = fit(s) - count(s, Region::ALPHA);
					const int64_t cap = phase == Phase::LEAVE ? t.outMs : t.backMs;
					if ((inside == 0 && held >= t.enterGapMs) || held >= cap) {
						nextWarzone(s, inside == 0 ? "everybody is back" : "not waiting any longer");
					}
					break;
				}
				case Phase::HOME:
					if (s.members.empty() || held >= t.homeMs) {
						go(Phase::DONE, now, s.members.empty() ? "everybody left" : "time is up");
					}
					break;
				case Phase::DONE:
					break;
			}
		}

		/** Out of the room, together again beside the geode, and the march backwards. */
		void leaveDeep(const Snap &s) {
			const int64_t now = s.now, held = now - since;
			const int32_t field = count(s, Region::FIELD, wz);
			if (phase == Phase::LEAVE) {
				const int32_t room = count(s, Region::ROOM, wz);
				if ((room == 0 && held >= 3'000) || held >= t.outMs) {
					if (field > 0) {
						go(Phase::BACK, now, room == 0 ? "everybody is out" : "not waiting any longer");
					} else {
						nextWarzone(s, "nobody is inside");
					}
				}
				return;
			}
			if ((field == 0 && held >= t.enterGapMs) || held >= t.deepBackMs) {
				nextWarzone(s, field == 0 ? "everybody is back" : "not waiting any longer");
			} else if (!backOpen) {
				march(s);
			}
		}

		/** The crystal at the front of the march that still has to be mined, -1: none. */
		int32_t mineHere() const {
			if (phase == Phase::MARCH) {
				for (size_t i = 0; i < enc().mines.size(); ++i) {
					if (enc().mines[i].node == front && ((mined >> i) & 1) == 0) {
						return static_cast<int32_t>(i);
					}
				}
			}
			return -1;
		}
		bool inField(const Member &m) const {
			const Where w = whereIs(hub, m.at);
			return w.region == Region::FIELD && w.wz == wz && !isLost(m.id);
		}
		int32_t piecesHeld(const Snap &s) const {
			int32_t n = 0;
			for (const auto &m : s.members) {
				n += inField(m) ? m.pieces : 0;
			}
			return n;
		}
		/** True: the march halts here, whoever has not tried this crystal does. */
		bool mine(const Snap &s, bool tankNear) {
			const int32_t i = mineHere();
			mining = -1;
			if (i < 0 || !tankNear) {
				return false;
			}
			const int32_t carry = wz < 2 && ((todo >> (wz + 1)) & 1) != 0 ? enc().carry : 0;
			const int32_t held = piecesHeld(s), need = t.pieces + t.piecesSpare + carry - s.given - held;
			const auto can = std::count_if(s.members.begin(), s.members.end(), [&](const Member &m) { return m.id != tank && ((m.canMine >> i) & 1) != 0 && inField(m); });
			if (miningAt == 0) {
				miningAt = s.now;
				say("crystal " + std::to_string(i + 1) + ": " + std::to_string(held) + " pieces, " + std::to_string(std::max(0, need)) + " more wanted, " + std::to_string(can) + " can try");
			}
			if (need > 0 && can > 0 && s.now - miningAt < t.mineMs) {
				mining = i;
				return true;
			}
			say("crystal " + std::to_string(i + 1) + " done after " + std::to_string((s.now - miningAt) / 1000) + "s: " + std::to_string(held) + " pieces");
			mined |= 1u << i;
			miningAt = 0;
			return false;
		}

		void march(const Snap &s) {
			const int64_t now = s.now;
			const bool back = phase == Phase::BACK;
			const auto route = way(wz);
			const auto open = [&](const char* why) {
				say(std::string("the way back is over: ") + why);
				backOpen = true;
				backOpenAt = now;
			};
			const int32_t last = static_cast<int32_t>(route.size()) - 1;
			const Member* tk = tankOf(s);
			int32_t there = 0, close = 0;
			for (const auto &m : s.members) {
				const Where w = whereIs(hub, m.at);
				Mem &mm = mem[m.id];
				if (mm.lost || w.wz != wz || (w.region != Region::FIELD && w.region != Region::ANTE)) {
					continue;
				}
				++there;
				const int32_t behind = w.region == Region::FIELD ? front - mm.node : front + 2;
				const auto own = seat.find(m.id);
				close += m.id == tank || (own != seat.end() && seatFront == front && dist(m.at, own->second) <= 2) ? 1 : 0;
				if (behind * 6 < t.lostTiles || front < 6) {
					mm.behindAt = 0;
				} else if (mm.behindAt == 0) {
					mm.behindAt = now;
				} else if (now - mm.behindAt >= t.lostMs) {
					mm.lost = true;
					say("left behind: " + std::to_string(m.id) + " at node " + std::to_string(mm.node) + " of front " + std::to_string(front));
				}
			}
			if (there < t.fightMin) {
				if (back) {
					open("too few");
				} else {
					skip(s, "the march broke up");
				}
				return;
			}
			const bool tankThere = tk != nullptr && whereIs(hub, tk->at).region == Region::FIELD && dist(tk->at, route[static_cast<size_t>(front)]) <= 3;
			const bool tankNear = tk != nullptr && whereIs(hub, tk->at).region == Region::FIELD && mem[tank].node >= front - 1;
			bool calm = true;
			if (tk != nullptr) {
				for (const auto &f : s.foes) {
					calm = calm && !(f.aims != 0 && f.seen && dist(f.at, tk->at) <= 5);
				}
			}
			if (mine(s, tankNear)) {
				frontAt = now;
				return; // the time for it is limited
			}
			const int64_t atNode = now - frontAt;
			if ((tankThere && calm && close * 100 >= there * 75) || (tankNear && atNode >= t.nodeMs) || atNode >= 3 * t.nodeMs) {
				if (front >= last) {
					if (tankNear) {
						if (back) {
							open("there");
						} else {
							go(Phase::TRIGGER, now, "the march is over");
						}
						return;
					}
				} else {
					++front;
					frontAt = now;
				}
			}
			if (now - since >= (enc().mech == Mech::GEODE ? t.deepMarchMs : t.marchCapMs)) {
				if (back) {
					open("it took too long");
				} else if (front * 10 >= last * 8) {
					go(Phase::TRIGGER, now, "nearly there");
				} else {
					skip(s, "the march took too long");
				}
			}
		}

		/** Two who put the pieces in: they stand still, so neither the tank nor a healer, nor a fighter if there is somebody else. */
		uint32_t pickFeeder(const Snap &s, size_t i) const {
			const Member* best = nullptr;
			const auto rank = [&](const Member &m) { return (isMelee(m.role) ? 1000 : 0) + dist(m.at, enc().feed[i]); };
			for (const auto &m : s.members) {
				if (inField(m) && m.id != tank && m.role != Role::HEALER && m.id != feeder[1 - i] && (best == nullptr || rank(m) < rank(*best))) {
					best = &m;
				}
			}
			return best != nullptr ? best->id : 0;
		}
		/** Everybody in front of the portal: who goes in first stands closest. The two feeders are at doors of it anyway. */
		void lanes(const Snap &s) {
			const auto rank = [&](const Member* m) {
				return m->id == tank ? 0 : m->role == Role::HEALER ? 1
					: m->role == Role::MAGE                        ? 2
					: m->role == Role::PALADIN                     ? 3
					: m->role == Role::MONK                        ? 4
																   : 5;
			};
			std::vector<const Member*> who;
			for (const auto &m : s.members) {
				if (inField(m) && !lane.contains(m.id) && m.id != feeder[0] && m.id != feeder[1]) {
					who.push_back(&m);
				}
			}
			std::stable_sort(who.begin(), who.end(), [&](const Member* a, const Member* b) { return rank(a) < rank(b); });
			for (const Member* m : who) {
				lane[m->id] = static_cast<int32_t>(lane.size());
			}
		}
		Pt lanePlace(const Member &m) const {
			const Encounter &e = enc();
			for (size_t i = 0; i < e.feed.size(); ++i) {
				if (feeder[i] == m.id) {
					return e.feed[i];
				}
			}
			const auto it = lane.find(m.id);
			int32_t n = it != lane.end() ? it->second : static_cast<int32_t>(lane.size());
			for (const Pt p : e.portalWait) {
				if (std::find(e.feed.begin(), e.feed.end(), p) == e.feed.end() && n-- == 0) {
					return p;
				}
			}
			return e.portalWait.back();
		}
		/** Which feeder may put the last ones in: only one, so that nobody is a piece ahead. */
		size_t lastFeeder(const Snap &s) const {
			const Member* f = s.find(feeder[0]);
			return f != nullptr && s.lying[0] + f->pieces > 0 ? 0 : 1;
		}
		bool feeds(const Snap &s, const Member &m, size_t i) const {
			if (phase != Phase::TRIGGER || s.lying[i] + m.pieces <= 0 || m.at != enc().feed[i] || s.given >= t.pieces) {
				return false;
			}
			return s.given < t.pieces - 2 || (lastFeeder(s) == i && (s.given < t.pieces - 1 || lastPiece));
		}
		void geode(const Snap &s) {
			const int64_t now = s.now;
			for (size_t i = 0; i < feeder.size(); ++i) {
				const Member* f = s.find(feeder[i]);
				if (f == nullptr || !inField(*f)) {
					feeder[i] = pickFeeder(s, i);
					lane.erase(feeder[i]);
					say("puts the pieces in: " + std::to_string(feeder[i]));
				}
			}
			lanes(s);
			int32_t all = 0, ready = 0, own = 0, held = s.lying[0] + s.lying[1];
			bool calm = true;
			for (const auto &m : s.members) {
				if (inField(m)) {
					++all;
					ready += dist(m.at, lanePlace(m)) <= 2 ? 1 : 0;
					held += m.pieces;
					own += m.id == feeder[0] || m.id == feeder[1] ? m.pieces : 0;
				}
			}
			for (const auto &f : s.foes) {
				calm = calm && !(f.aims != 0 && f.seen && dist(f.at, enc().portal) <= 6);
			}
			// As many throw as are still missing beside the geode.
			givers.clear();
			int32_t want = t.pieces - s.given - s.lying[0] - s.lying[1] - own;
			for (const auto &m : s.members) {
				if (want > 0 && m.pieces > 0 && inField(m) && m.id != feeder[0] && m.id != feeder[1]) {
					givers.insert(m.id);
					--want;
				}
			}
			if (s.given >= t.pieces - 1) {
				lastPieceAt = lastPieceAt == 0 ? now : lastPieceAt;
				if (!lastPiece && ((ready * 10 >= all * 9 && calm) || now - lastPieceAt >= t.lastPieceMs)) {
					lastPiece = true;
					say("the last piece: " + std::to_string(ready) + " of " + std::to_string(all) + " stand ready" + (calm ? "" : ", monsters around"));
				}
			}
			fewAt = s.given + held >= t.pieces ? 0 : fewAt == 0 ? now : fewAt;
			if (fewAt != 0 && now - fewAt >= t.fewPiecesMs) {
				skip(s, "too few pieces");
			} else if (now - since >= t.geodeMs) {
				skip(s, "the geode was not full in time");
			}
		}

		void trigger(const Snap &s) {
			const int64_t now = s.now, held = now - since;
			const Mech mech = enc().mech;
			if (mech != Mech::WALL && s.triggered && mechAt == 0) {
				mechAt = now;
				result().triggered = true;
				say("the mechanic runs");
			}
			if (s.portalOpen) {
				openAt = now;
				result().triggered = true;
				go(Phase::PORTAL, now, "the portal is open");
				return;
			}
			if (count(s, Region::FIELD, wz) < t.fightMin) {
				skip(s, "too few at the trigger");
				return;
			}
			if (mech == Mech::WALL) {
				if (const Foe* w = foeOf(s, FoeKind::WEEPER, wall::HOME); w != nullptr && dist(w->at, wall::HOME) <= wall::STRAY) {
					weeperAt = now;
					if (dist(w->at, wall::HOME) <= 3) {
						offWallAt = 0;
					} else if (offWallAt == 0) {
						offWallAt = now;
					}
					if (!cull && offWallAt != 0 && now - offWallAt >= t.wallFetchMs) {
						cull = true; // the group stands round it, or it is stuck
						say("the weeper does not come back to the wall: kill it and wait for the next one");
					}
					if (wall::atWall(w->at)) {
						atWallAt = now;
					}
					// A step aside is fine; off the wall for longer the ring opens again, or the weeper is shut in beside it.
					plugged = plugged ? dist(w->at, wall::HOME) <= 3 && now - atWallAt < t.wallOffMs : wall::atWall(w->at) && tankOf(s) != nullptr && dist(tankOf(s)->at, w->at) <= 1;
				} else {
					plugged = cull = false;
					offWallAt = 0;
				}
				if (held >= t.wallCapMs || (weeperAt == 0 && held >= t.wallWaitWeeperMs)) {
					skip(s, "the wall did not open");
				}
				return;
			}
			if (mech == Mech::GEODE) {
				geode(s);
				return;
			}
			if (mechAt == 0) {
				// Somebody has to start it. It changes hands every 20 s, so one stuck bot does not cost the run.
				int32_t at = 0, all = 0;
				for (const auto &m : s.members) {
					if (whereIs(hub, m.at).region == Region::FIELD) {
						++all;
						at += dist(m.at, enc().trigger) <= 12 ? 1 : 0;
					}
				}
				const bool ready = at * 10 >= all * 7 || held >= 25'000;
				if (ready && s.triggerReady && (user == 0 || s.find(user) == nullptr || now - userAt >= 20'000)) {
					user = pickUser(s);
					userAt = now;
					++userTries;
					say("starts the mechanic: " + std::to_string(user));
				}
				if (held >= t.startTriesMs) {
					skip(s, s.triggerReady ? "the mechanic did not start" : "somebody was here before us");
				}
				return;
			}
			const int64_t cap = mech == Mech::CRYSTAL ? t.crystalGiveUpMs : t.versCapMs;
			if (now - mechAt >= cap) {
				skip(s, "the portal did not open");
			}
		}
		uint32_t pickUser(const Snap &s) const {
			// The tank wakes Versperoth (it is put in front of him); the crystal takes whoever is closest, somebody else on each try.
			if (enc().mech == Mech::VERSPEROTH && userTries == 0) {
				return tank;
			}
			std::vector<const Member*> v;
			for (const auto &m : s.members) {
				if (whereIs(hub, m.at).region == Region::FIELD && !isLost(m.id) && (enc().mech == Mech::CRYSTAL ? m.role != Role::HEALER && m.id != tank : isMelee(m.role))) {
					v.push_back(&m);
				}
			}
			if (v.empty()) {
				return tank;
			}
			std::sort(v.begin(), v.end(), [&](const Member* a, const Member* b) {
				const int32_t da = dist(a->at, enc().trigger), db = dist(b->at, enc().trigger);
				return da != db ? da < db : a->id < b->id;
			});
			return v[static_cast<size_t>(userTries) % v.size()]->id;
		}

		void pickFocus(const Snap &s) {
			const Member* tk = tankOf(s);
			const Pt c = tk != nullptr ? tk->at : enc().trigger;
			const Foe* f = nullptr;
			if (phase == Phase::SETUP || phase == Phase::FIGHT) {
				f = foeOf(s, FoeKind::BOSS, c);
			} else if (phase == Phase::TRIGGER && enc().mech == Mech::VERSPEROTH) {
				f = foeOf(s, FoeKind::VERSPEROTH, c);
			} else if (phase == Phase::PORTAL && enc().mech == Mech::WALL) {
				f = foeOf(s, FoeKind::WEEPER, enc().portal);
			} else if (cull) {
				f = foeOf(s, FoeKind::WEEPER, wall::HOME);
			}
			if (f == nullptr && !(phase == Phase::TRIGGER && enc().mech == Mech::WALL)) {
				// On the way: the foe at the tank, kept until it is dead or gone.
				f = s.foe(focus);
				if (f != nullptr && (dist(f->at, c) > 7 || !f->seen)) {
					f = nullptr;
				}
				if (f == nullptr) {
					for (const auto &x : s.foes) {
						if (!x.seen || dist(x.at, c) > 6) {
							continue;
						}
						const auto rank = [&](const Foe &y) { return dist(y.at, c) * 100 + y.hpPct - (y.aims == tank ? 150 : 0); };
						if (f == nullptr || rank(x) < rank(*f)) {
							f = &x;
						}
					}
				}
			}
			focus = f != nullptr ? f->id : 0;
		}

		void assignHeals(const Snap &s) {
			ward.clear();
			std::vector<const Member*> healers;
			for (const auto &m : s.members) {
				if (m.role == Role::HEALER) {
					healers.push_back(&m);
				}
			}
			// Two of them look after the tank, the same two as long as they live and are near.
			const Member* tk = tankOf(s);
			std::erase_if(duty, [&](uint32_t id) {
				const Member* h = s.find(id);
				return h == nullptr || tk == nullptr || dist(h->at, tk->at) > 14;
			});
			if (tk != nullptr) {
				std::vector<const Member*> by = healers;
				std::stable_sort(by.begin(), by.end(), [&](const Member* a, const Member* b) { return dist(a->at, tk->at) < dist(b->at, tk->at); });
				for (const auto* h : by) {
					if (duty.size() >= 2) {
						break;
					}
					if (dist(h->at, tk->at) <= 14 && std::find(duty.begin(), duty.end(), h->id) == duty.end()) {
						duty.push_back(h->id);
					}
				}
			}
			// The others each take a different wounded one in reach, the worst first; under 40 % two of them.
			std::vector<const Member*> hurt;
			for (const auto &m : s.members) {
				if (m.hpPct < 75 && m.hpPct > 0) {
					hurt.push_back(&m);
				}
			}
			std::sort(hurt.begin(), hurt.end(), [](const Member* a, const Member* b) { return a->hpPct != b->hpPct ? a->hpPct < b->hpPct : a->id < b->id; });
			for (const auto* w : hurt) {
				int32_t want = w->hpPct < 40 ? 2 : 1;
				while (want-- > 0) {
					const Member* best = nullptr;
					for (const auto* h : healers) {
						const bool onDuty = std::find(duty.begin(), duty.end(), h->id) != duty.end();
						if (h->id == w->id || ward.contains(h->id) || dist(h->at, w->at) > 7 || (onDuty && tk != nullptr && tk->hpPct < 85 && w->id != tank)) {
							continue;
						}
						if (best == nullptr || dist(h->at, w->at) < dist(best->at, w->at)) {
							best = h;
						}
					}
					if (best == nullptr) {
						break;
					}
					ward[best->id] = w->id;
				}
			}
		}

		void assignPlugs(const Snap &s) {
			const Foe* w = foeOf(s, FoeKind::WEEPER, wall::HOME);
			std::vector<Pt> tiles;
			if (plugged && w != nullptr) {
				tiles = wall::plugTiles(w->at);
				if (const Member* tk = tankOf(s); tk != nullptr && wall::tankStand(w->at, tk->at) == wall::SIDE) {
					std::erase(tiles, wall::SIDE); // the tank closes this one himself
				}
			}
			// Kept as long as the tile is still one of them.
			for (auto &[id, m] : mem) {
				const auto it = std::find(tiles.begin(), tiles.end(), m.plug);
				if (m.plug.set() && it != tiles.end() && s.find(id) != nullptr && id != tank) {
					tiles.erase(it);
				} else {
					m.plug = {};
				}
			}
			// Whoever can take the hits first; the tank stands where he likes and holds the weeper.
			static constexpr Role ORDER[] = { Role::BLOCKER, Role::MONK, Role::PALADIN, Role::MAGE };
			for (const Role r : ORDER) {
				while (!tiles.empty()) {
					const Member* best = nullptr;
					size_t tile = 0;
					for (const auto &m : s.members) {
						if (m.role != r || m.id == tank || mem[m.id].plug.set() || isLost(m.id) || whereIs(hub, m.at).region != Region::FIELD) {
							continue;
						}
						for (size_t i = 0; i < tiles.size(); ++i) {
							if (best == nullptr || dist(m.at, tiles[i]) < dist(best->at, tiles[tile])) {
								best = &m;
								tile = i;
							}
						}
					}
					if (best == nullptr) {
						break;
					}
					mem[best->id].plug = tiles[tile];
					tiles.erase(tiles.begin() + static_cast<std::ptrdiff_t>(tile));
				}
			}
		}

		/** The place of a role in a list, given out once per warzone, so two bots never want the same tile. */
		int32_t slotOf(const Snap &s, const Member &m) {
			Mem &mm = mem[m.id];
			if (mm.slot >= 0) {
				return mm.slot;
			}
			const auto group = [&](const Member &x) { return x.id == tank ? 0 : isMelee(x.role) ? 1
				                                                         : x.role == Role::HEALER ? 2
				                                                                                  : 3; };
			std::vector<bool> used(64, false);
			const int32_t g = group(m);
			for (const auto &x : s.members) {
				const Mem &o = mem[x.id];
				if (x.id != m.id && o.slot >= 0 && (group(x) == g || (group(x) <= 1 && g <= 1))) {
					used[static_cast<size_t>(o.slot)] = true;
				}
			}
			if (g == 0) {
				return mm.slot = 0;
			}
			int32_t i = g == 1 ? 1 : 0;
			while (i < 63 && used[static_cast<size_t>(i)]) {
				++i;
			}
			return mm.slot = i;
		}
		Pt placeIn(const Snap &s, const Member &m, std::span<const Pt> melee, std::span<const Pt> heal, std::span<const Pt> shoot) {
			const size_t i = static_cast<size_t>(slotOf(s, m));
			if (m.id == tank || isMelee(m.role)) {
				// More fighters than places next to it: they stand with the shooters, from the far end.
				return i < melee.size() ? melee[i] : shoot[shoot.size() - 1 - (i - melee.size()) % shoot.size()];
			}
			if (m.role == Role::HEALER) {
				return i < heal.size() ? heal[i] : shoot[shoot.size() / 2 + (i - heal.size()) % (shoot.size() / 2)];
			}
			return shoot[i % shoot.size()];
		}
		Pt waitPlace(const Member &m, std::span<const Pt> list) const {
			const auto it = mem.find(m.id);
			return list[static_cast<size_t>(it != mem.end() ? it->second.order : 0) % list.size()];
		}
		/** The tiles somebody can walk to from `from`, with the number of steps, closest first. */
		static std::vector<std::pair<Pt, int32_t>> flood(const Snap &s, Pt from, int32_t steps, size_t tiles) {
			std::vector<std::pair<Pt, int32_t>> out { { from, 0 } };
			out.reserve(std::min<size_t>(tiles + 8, 8192));
			const int32_t wide = 2 * steps + 1; // a plain grid: the open hub has thousands of tiles
			std::vector<uint8_t> had(static_cast<size_t>(wide) * wide);
			const auto cell = [&](Pt p) -> uint8_t & { return had[static_cast<size_t>(p.y - from.y + steps) * wide + static_cast<size_t>(p.x - from.x + steps)]; };
			cell(from) = 1;
			for (size_t i = 0; i < out.size() && out.size() < tiles; ++i) {
				const auto [p, d] = out[i];
				if (d >= steps) {
					break;
				}
				for (const Pt r : RING) {
					const Pt q { p.x + r.x, p.y + r.y, p.z };
					if (cell(q) == 0) {
						cell(q) = 1;
						if (s.isFree(q)) {
							out.emplace_back(q, d + 1);
						}
					}
				}
			}
			return out;
		}
		/**
		 * On the march everybody has a tile of its own, as close to the main tank as the cave allows: the fighters next to it,
		 * its two healers behind them, then the others. Nobody stands further ahead than the tank. The formation moves on when the
		 * tank is nearly at the next node, so it takes the first bites.
		 */
		void formation(const Snap &s) {
			const auto route = way(wz);
			const int32_t last = static_cast<int32_t>(route.size()) - 1;
			const Member* tk = tankOf(s);
			const Pt node = route[static_cast<size_t>(front)];
			const bool moves = seatFront != front;
			if (moves && front > 0 && tk != nullptr && dist(tk->at, node) > 4 && s.now - frontAt < 2500) {
				return;
			}
			if (!moves && s.now - seatAt < 1000) {
				return;
			}
			seatFront = front;
			seatAt = s.now;
			std::vector<const Member*> who;
			for (const auto &m : s.members) {
				const Where w = whereIs(hub, m.at);
				if (m.id != tank && !isLost(m.id) && w.region == Region::FIELD && w.wz == wz && mem[m.id].node >= front - 3) {
					who.push_back(&m);
				}
			}
			const auto rank = [&](const Member* m) {
				const bool isDuty = std::find(duty.begin(), duty.end(), m->id) != duty.end();
				return (isMelee(m->role) ? 0 : isDuty ? 100 : 200) + mem[m->id].order;
			};
			std::sort(who.begin(), who.end(), [&](const Member* a, const Member* b) { return rank(a) < rank(b); });
			// How far it still is to the way ahead: from the tank's node, and from every tile.
			std::map<std::pair<int32_t, int32_t>, int32_t> on;
			if (front < last) {
				for (const auto &[p, d] : flood(s, route[static_cast<size_t>(std::min(last, front + 2))], 30, 900)) {
					on[{ p.x, p.y }] = d;
				}
			}
			const auto toGo = [&](Pt p) {
				const auto it = on.find({ p.x, p.y });
				return it != on.end() ? it->second : FAR_AWAY;
			};
			const int32_t mine = toGo(node);
			std::vector<Pt> spots;
			for (const auto &[p, d] : flood(s, node, 14, 160)) {
				const bool ahead = mine != FAR_AWAY && toGo(p) < mine;
				const bool taken = std::any_of(s.foes.begin(), s.foes.end(), [&, at = p](const Foe &f) { return f.at == at; });
				if (d == 0 || (ahead && d > 1) || taken || (tk != nullptr && tk->at == p) || hub.encounters[static_cast<size_t>(wz)].inPad == p) {
					continue;
				}
				spots.push_back(p);
				if (spots.size() >= who.size()) {
					break;
				}
			}
			std::map<uint32_t, Pt> next;
			const auto give = [&](const Member* m, size_t from, size_t to, bool keep) {
				const auto old = seat.find(m->id);
				Pt best;
				for (size_t i = from; i < to; ++i) {
					if (!spots[i].set()) {
						continue;
					}
					if (keep && old != seat.end() && old->second == spots[i]) {
						best = spots[i];
						break;
					}
					if (!keep && (!best.set() || dist(spots[i], m->at) < dist(best, m->at))) {
						best = spots[i];
					}
				}
				if (best.set()) {
					next[m->id] = best;
					*std::find(spots.begin(), spots.end(), best) = Pt {};
				}
			};
			const size_t melee = std::min(spots.size(), static_cast<size_t>(std::count_if(who.begin(), who.end(), [](const Member* m) { return isMelee(m->role); })));
			for (const bool keep : { true, false }) { // whoever has a good tile keeps it
				for (const Member* m : who) {
					if (!next.contains(m->id)) {
						const bool f = isMelee(m->role);
						give(m, f ? 0 : melee, f ? melee : spots.size(), keep);
					}
				}
			}
			seat = std::move(next);
		}
		/** A few at a time walk to a pad, a portal or a chest; the others wait where they stand. */
		void queues(const Snap &s) {
			std::vector<std::pair<Pt, std::vector<const Member*>>> lines;
			for (const auto &m : s.members) {
				const Order &o = orders[m.id];
				if (o.go != Go::THROUGH && o.go != Go::USE) {
					continue;
				}
				auto it = std::find_if(lines.begin(), lines.end(), [&](const auto &l) { return l.first == o.at; });
				if (it == lines.end()) {
					lines.push_back({ o.at, {} });
					it = lines.end() - 1;
				}
				it->second.push_back(&m);
			}
			for (auto &[at, who] : lines) {
				std::sort(who.begin(), who.end(), [&, to = at](const Member* a, const Member* b) {
					const int32_t da = dist(a->at, to), db = dist(b->at, to);
					return da != db ? da < db : mem[a->id].order < mem[b->id].order;
				});
				for (size_t i = 0; i < who.size(); ++i) {
					Order &o = orders[who[i]->id];
					const bool rush = enc().mech == Mech::GEODE && at == enc().portal; // it closes after eight seconds
					if (!rush && static_cast<int32_t>(i) >= (o.go == Go::USE ? t.chestQueue : t.queue)) {
						o.go = Go::HOLD;
						o.goWhy = "waits its turn";
					}
				}
			}
		}
		Order along(const Member &m, int32_t w, int32_t target, const char* why) const {
			const auto route = way(w);
			const int32_t node = std::max(0, mem.at(m.id).node), last = static_cast<int32_t>(route.size()) - 1;
			target = std::clamp(target, 0, last);
			const int32_t next = target > node ? std::min(target, node + 2) : target < node ? std::max(target, node - 2)
			                                                                               : target;
			return Order { .go = Go::WALK, .at = route[static_cast<size_t>(next)], .slack = m.id == tank ? 1 : 2, .goWhy = why };
		}
		static int64_t key(Pt p) {
			return (static_cast<int64_t>(p.y) << 32) | p.x;
		}
		/** The ground around a place, one piece further. All at once stopped the server for 50 to 60 ms. */
		const Ground &grow(const Snap &s, Pt to) {
			Ground &g = grounds[{ to.x, to.y, to.z }];
			if (g.done || g.grownAt == s.now) {
				return g;
			}
			if (g.order.empty()) {
				g.steps.reserve(12000);
				g.order.reserve(8200);
				g.order.emplace_back(to, 0);
				g.steps.emplace(key(to), 0);
			}
			g.grownAt = s.now;
			for (const size_t end = g.next + 250; g.next < end && g.next < g.order.size() && g.order.size() < 8000; ++g.next) {
				const auto [p, d] = g.order[g.next];
				for (const Pt r : RING) {
					const Pt q { p.x + r.x, p.y + r.y, p.z };
					const auto [it, isNew] = g.steps.try_emplace(key(q), BLOCKED);
					if (isNew && s.isFree(q)) {
						it->second = d + 1;
						g.order.emplace_back(q, d + 1);
					}
				}
			}
			g.done = g.next >= g.order.size() || g.order.size() >= 8000;
			return g;
		}
		/** Has the ways over the open hub ready before somebody needs them: one piece per step, the next warzone's first. */
		void surveyHub(const Snap &s) {
			const auto ready = [&](Pt to) { return !to.set() || grow(s, to).done; };
			const int32_t next = after(wz);
			if (ready(hub.wait[0]) && ready(enc().anteWait[0]) && (next < 0 || ready(hub.encounters[static_cast<size_t>(next)].anteWait[0]))) {
				ready(hub.alphaExit);
			}
		}
		/** A long way over open ground, a few steps at a time: the goal of a stretch stays the same until it is nearly reached. */
		Order stroll(const Snap &s, const Member &m, Pt to, const char* why) {
			const Ground &ground = grow(s, to);
			const auto &f = ground.steps;
			Pt at = m.at;
			const auto here = f.find(key(at));
			if (here == f.end() || here->second == BLOCKED) {
				return !ground.done ? Order { .goWhy = "looks for the way" } : Order { .go = Go::WALK, .at = to, .slack = 2, .goWhy = why };
			}
			int32_t d = here->second;
			const int32_t goal = std::max(0, (d - 3) / 6 * 6);
			while (d > goal) {
				Pt best = at;
				for (const Pt o : RING) { // straight steps first: a diagonal one takes three times as long
					const Pt q { at.x + o.x, at.y + o.y, at.z };
					const auto it = f.find(key(q));
					if (it != f.end() && it->second < d && (best == at || (o.x == 0 || o.y == 0))) {
						best = q;
					}
				}
				if (best == at) {
					break;
				}
				at = best;
				--d;
			}
			return Order { .go = Go::WALK, .at = at, .slack = goal == 0 ? 2 : 1, .goWhy = why };
		}
		/** The open hub: to the porch of the next warzone, from porch to porch, and home. */
		Order overHub(const Snap &s, const Member &m, const Where &w, bool home) {
			if (home) {
				return dist(m.at, hub.alphaExit) <= 8 ? Order { .go = Go::THROUGH, .at = hub.alphaExit, .goWhy = "leaves the hub" } : stroll(s, m, hub.alphaExit, "leaves the hub");
			}
			if (phase == Phase::GATHER) {
				return dist(m.at, hub.wait[0]) > 14 ? stroll(s, m, hub.wait[0], "to the others") : Order {};
			}
			const Encounter &e = enc();
			if (w.region != Region::ANTE || w.wz != wz) {
				return stroll(s, m, e.anteWait[0], "to the entrance");
			}
			if (phase != Phase::MARCH || front >= 6 || isLost(m.id)) { // the others are far ahead: it waits here until they are back
				return {};
			}
			const Member* tk = tankOf(s);
			if (m.id != tank && tk != nullptr && whereIs(hub, tk->at).region != Region::FIELD && s.now - since < t.tankFirstMs) {
				return Order {};
			}
			return Order { .go = Go::THROUGH, .at = e.inPad, .goWhy = "into the warzone" };
		}

		/** The way from where the member is to where the phase wants it. HOLD: it is there. */
		Order travelOf(const Snap &s, const Member &m, const Where &w) {
			const auto through = [](Pt p, const char* why) { return Order { .go = Go::THROUGH, .at = p, .goWhy = why }; };
			const bool home = phase == Phase::HOME || phase == Phase::DONE, back = home || isLost(m.id);
			switch (w.region) {
				case Region::OUTSIDE:
					return {};
				case Region::BASE: {
					if (home && !m.homePad.set() && hub.street.has(m.at)) {
						return Order { .go = Go::GONE, .goWhy = "is home" };
					}
					for (const auto &l : home ? hub.home : hub.in) {
						if (l.from.has(m.at)) {
							return through(l.through, l.why);
						}
					}
					return home && m.homePad.set() ? through(m.homePad, "home pad") : through(hub.in[0].through, hub.in[0].why);
				}
				case Region::ALPHA:
					if (hub.open) {
						return overHub(s, m, w, home);
					}
					if (home) {
						return through(hub.alphaExit, "leaves Alpha");
					}
					if (!back && inWarzone() && phase <= Phase::MARCH && front < 6) { // later nobody would wait for it
						return through(enc().pad, "into the warzone");
					}
					return {};
				case Region::ANTE: {
					if (hub.open) {
						return overHub(s, m, w, home);
					}
					const Encounter &e = hub.encounters[static_cast<size_t>(w.wz)];
					if (back || w.wz != wz || phase > Phase::MARCH || (phase == Phase::MARCH && front >= 6)) {
						return through(e.outPad, "back to Alpha");
					}
					if (phase == Phase::MARCH) {
						return through(e.inPad, "into the field");
					}
					return {};
				}
				case Region::FIELD: {
					const Encounter &e = hub.encounters[static_cast<size_t>(w.wz)];
					// Whoever did not get into the room waits in front of it when the group walks back together.
					const bool stay = !back && w.wz == wz && phase >= Phase::ENTER && (phase <= Phase::PORTAL || (hub.marchBack && !(phase == Phase::BACK && backOpen)));
					if (!stay) {
						if (phase == Phase::BACK && hub.marchBack && w.wz == wz) { // the tank goes last
							if (m.id == tank && count(s, Region::FIELD, wz) > 3 && s.now - backOpenAt < 10'000) {
								return {};
							}
							const int32_t end = static_cast<int32_t>(way(wz).size()) - 1;
							return mem[m.id].node >= end - 1 ? through(e.backPad, "back pad") : along(m, wz, end, "walks back");
						}
						if (mem[m.id].node <= 1) {
							return through(e.backPad, "back pad");
						}
						return along(m, w.wz, 0, "walks back");
					}
					if (phase == Phase::PORTAL) {
						if (e.mech == Mech::WALL && s.now - openAt >= t.wallClearMs && m.at.x < wall::X) {
							return {}; // the wall comes back: nobody starts through it now
						}
						if (dist(m.at, e.portal) > 20 && dist(m.at, e.route.back()) > 10) {
							return along(m, wz, static_cast<int32_t>(e.route.size()) - 1, "to the portal");
						}
						return through(e.portal, "through the portal");
					}
					return {};
				}
				case Region::ROOM: {
					const Encounter &e = hub.encounters[static_cast<size_t>(w.wz)];
					if (e.annex.has(m.at)) {
						return through(e.annexExit, "leaves the pump room");
					}
					if (home || w.wz != wz || phase == Phase::LEAVE || phase == Phase::BACK || phase == Phase::ENTER || phase == Phase::MARCH) {
						return through(e.roomExit, "leaves the room");
					}
					return {};
				}
			}
			return {};
		}

		Order decide(const Snap &s, const Member &m) {
			Ctx c;
			c.s = &s;
			c.r = this;
			c.h = &hub;
			c.m = &m;
			c.w = whereIs(hub, m.at);
			c.phase = phase;
			c.e = c.w.wz >= 0 ? &hub.encounters[static_cast<size_t>(c.w.wz)] : &enc();
			c.here = c.w.wz == wz && inWarzone();
			c.travel = travelOf(s, m, c.w);
			c.place = m.at;
			c.slack = 1;
			c.focus = s.foe(focus);
			c.user = m.id == user && mechAt == 0;
			for (const auto &f : s.foes) {
				if (f.seen && !f.immune && worth(f.kind) > 0 && dist(f.at, m.at) <= 7 && (c.nearest == nullptr || dist(f.at, m.at) < dist(c.nearest->at, m.at))) {
					c.nearest = &f;
				}
			}
			const Encounter &e = *c.e;
			if (c.w.region == Region::ALPHA) {
				c.place = waitPlace(m, hub.wait);
			} else if (c.w.region == Region::ANTE) {
				c.place = waitPlace(m, e.anteWait);
			} else if (c.w.region == Region::FIELD && c.here) {
				fieldPlace(s, m, c);
			} else if (c.w.region == Region::ROOM && c.here) {
				c.place = placeIn(s, m, e.melee, e.heal, e.shoot);
				c.slack = 0;
				c.boss = foeOf(s, FoeKind::BOSS, e.bossAt);
				if (isDeep(e.bossKind)) {
					c.focus = ownTarget(s, m, c);
				}
			}
			c.lastGround = c.boss != nullptr && !c.boss->seen;
			if (m.role == Role::HEALER) {
				const Member* tk = tankOf(s);
				const auto it = ward.find(m.id);
				c.ward = it != ward.end() ? it->second : 0;
				const auto d = std::find(duty.begin(), duty.end(), m.id);
				if (d != duty.end() && tk != nullptr && tk->hpPct < 90 && tk->id != m.id) {
					// The two take turns while he is fine, both heal when he is not.
					const bool turn = duty.size() < 2 || (s.now / 1000) % 2 == d - duty.begin();
					if (turn || tk->hpPct < 65) {
						c.ward = tank;
					}
				}
				c.wardIsTank = c.ward == tank && c.ward != 0;
				const int32_t nearest = static_cast<int32_t>(std::count_if(s.members.begin(), s.members.end(), [&](const Member &x) { return x.hpPct < 65 && dist(x.at, m.at) <= 3; }));
				c.mass = nearest >= 4;
			}
			Order o;
			// The Count's slimes heal him when they die beside him: no area spells from shortly before they come.
			o.noArea = c.wallQuiet || (e.bossKind == Boss::COUNT && c.w.region == Region::ROOM && c.boss != nullptr && c.boss->hpPct < 55);
			o.noFire = hub.noFire;
			o.own = c.place;
			const Strategy &st = strategyOf(m.id == tank ? Role::TANK : m.role == Role::TANK ? Role::BLOCKER
			                                                                                : m.role,
			                                e.bossKind, c.w.region == Region::ROOM || (phase == Phase::TRIGGER && c.w.region == Region::FIELD));
			const auto run = [&](const std::vector<Node> &nodes) {
				for (const auto &n : nodes) { // sorted: the first one that applies is the most important one
					if (n.when(c)) {
						n.make(c, o);
						return n.name;
					}
				}
				return "";
			};
			if (const char* n = run(st.move); n[0] != '\0' && std::strcmp(n, "pass") != 0) {
				o.goWhy = n;
			}
			// Never into what is about to be hit, nor through it to the exit.
			if (c.w.region == Region::ROOM && !struck(s, m.at) && ((o.go == Go::WALK && struck(s, o.at)) || (o.go == Go::THROUGH && crosses(s, m.at, o.at)))) {
				o.go = Go::HOLD;
				o.goWhy = "lets it pass";
			}
			o.aidWhy = run(st.aid);
			o.hitWhy = run(st.hit);
			return o;
		}
		static bool crosses(const Snap &s, Pt a, Pt b) {
			const Box way { std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y), a.z, a.z };
			return std::any_of(s.hazards.begin(), s.hazards.end(), [&](const Hazard &h) {
				return h.box.z0 <= a.z && h.box.z1 >= a.z && h.box.x0 <= way.x1 && h.box.x1 >= way.x0 && h.box.y0 <= way.y1 && h.box.y1 >= way.y0 && s.now <= h.at + 250;
			});
		}
		static bool struck(const Snap &s, Pt p) {
			return std::any_of(s.hazards.begin(), s.hazards.end(), [&](const Hazard &h) { return h.box.has(p) && s.now <= h.at + 250; });
		}
		/** Warzones 4-6: everybody for himself takes the most important one in reach, of those the closest. */
		const Foe* ownTarget(const Snap &s, const Member &m, const Ctx &c) const {
			const Foe* boss = c.boss != nullptr && c.boss->seen ? c.boss : nullptr;
			if (m.id == tank) {
				return boss; // he only holds it
			}
			// The Baron burns everything around him: fighters stay off him, and off what stands beside him.
			const bool keepOff = isMelee(m.role) && c.e->bossKind == Boss::BARON;
			if (boss != nullptr && m.role == Role::HEALER && !m.tagged && !boss->immune) {
				return boss; // the reward goes to whoever hurt it
			}
			const Foe* best = nullptr;
			for (const auto &f : s.foes) {
				if (!f.seen || f.immune || worth(f.kind) == 0 || dist(f.at, m.at) > (isMelee(m.role) ? 12 : 7) || (keepOff && (f.kind == FoeKind::BOSS || (boss != nullptr && dist(f.at, boss->at) < 4)))) {
					continue;
				}
				if (best == nullptr || worth(f.kind) > worth(best->kind) || (worth(f.kind) == worth(best->kind) && dist(f.at, m.at) < dist(best->at, m.at))) {
					best = &f;
				}
			}
			return best;
		}

		void fieldPlace(const Snap &s, const Member &m, Ctx &c) {
			const Encounter &e = *c.e;
			const int32_t last = static_cast<int32_t>(e.route.size()) - 1;
			if (e.mech == Mech::GEODE) {
				if (mining >= 0 && m.id != tank && ((m.canMine >> mining) & 1) != 0) {
					c.mine = &e.mines[static_cast<size_t>(mining)];
				}
				for (size_t i = 0; i < feeder.size() && phase == Phase::TRIGGER; ++i) {
					if (feeder[i] == m.id) {
						c.feeder = static_cast<int32_t>(i);
						c.feeds = feeds(s, m, i);
					}
				}
				if (phase == Phase::TRIGGER && givers.contains(m.id)) {
					const Pt to = e.feed[s.lying[0] <= s.lying[1] ? 0 : 1];
					if (dist(m.at, to) > 6) { // comes closer first
						c.place = to;
						c.slack = 5;
						return;
					}
					c.gives = to;
				}
			}
			if (marching() || phase == Phase::ENTER) {
				const auto own = seat.find(m.id);
				if (m.id != tank && own != seat.end()) {
					c.place = own->second;
					c.slack = 0;
					return;
				}
				const Order o = along(m, wz, front, "march");
				c.place = o.at;
				c.slack = m.id == tank ? 1 : 2;
				return;
			}
			if (phase == Phase::PORTAL) {
				c.boss = e.mech == Mech::WALL ? foeOf(s, FoeKind::WEEPER, e.portal) : nullptr;
				c.place = e.mech == Mech::GEODE ? lanePlace(m) : waitPlace(m, e.portalWait);
				return;
			}
			// At the trigger: whoever is still far away follows the route first.
			if (mem[m.id].node < last - 2 && dist(m.at, e.route[static_cast<size_t>(last)]) > 12) {
				c.place = along(m, wz, last, "march").at;
				c.slack = 3;
				return;
			}
			c.slack = 0;
			switch (e.mech) {
				case Mech::GEODE:
					c.place = lanePlace(m);
					break;
				case Mech::CRYSTAL:
					c.place = waitPlace(m, mechAt != 0 && s.now - mechAt >= t.crystalPortalMs ? e.portalWait : e.hold);
					break;
				case Mech::VERSPEROTH: {
					c.boss = foeOf(s, FoeKind::VERSPEROTH, e.trigger);
					c.place = mechAt != 0 ? placeIn(s, m, e.ringMelee, e.ringHeal, e.ringShoot) : waitPlace(m, e.hold);
					break;
				}
				case Mech::WALL: {
					c.wallQuiet = !cull;
					c.boss = foeOf(s, FoeKind::WEEPER, wall::HOME);
					c.place = waitPlace(m, e.hold);
					if (m.id == tank) {
						c.place = c.boss != nullptr ? wall::tankStand(c.boss->at, m.at) : wall::PULL_AT;
						// It may turn to anybody it sees and walk off to the group: the tank goes there, taunts it, and
						// comes back no faster than it follows.
						if (const Foe* w = c.boss; w != nullptr && !cull && !wall::atWall(w->at) && dist(w->at, wall::HOME) <= wall::STRAY) {
							if (w->aims != m.id) {
								c.place = w->at;
								c.slack = 1;
							} else if (dist(w->at, m.at) > wall::LEASH) {
								c.place = m.at;
							}
						}
					} else if (mem[m.id].plug.set()) {
						c.plug = true;
						c.place = mem[m.id].plug;
					} else if (plugged) {
						int32_t rank = 0; // among the members with the same job, by their fixed number
						for (const auto &x : s.members) {
							rank += x.role == m.role && x.id != tank && !mem[x.id].plug.set() && mem[x.id].order < mem[m.id].order ? 1 : 0;
						}
						if (m.role == Role::HEALER && rank < static_cast<int32_t>(std::size(wall::HEAL))) {
							c.place = wall::HEAL[rank];
						} else if (m.role == Role::PALADIN && rank < static_cast<int32_t>(std::size(wall::SHOOT))) {
							c.place = wall::SHOOT[rank];
						}
					}
					// The weeper keeps six at most: those that stand where they do nothing to the wall take the place of new ones.
					const auto strays = std::count_if(s.foes.begin(), s.foes.end(), [](const Foe &f) { return f.kind == FoeKind::PARASITE && !wall::killColumn(f.at); });
					for (const auto &f : s.foes) {
						if (f.kind != FoeKind::PARASITE || !f.seen || dist(f.at, m.at) > 7) {
							continue;
						}
						const bool column = wall::killColumn(f.at), other = c.parasite != nullptr && wall::killColumn(c.parasite->at);
						if ((column || strays >= 2) && (c.parasite == nullptr || (column != other ? column : f.hpPct < c.parasite->hpPct))) {
							c.parasite = &f;
						}
					}
					// Everything else that lives there takes the tiles that are needed: one after the other, first the one at the wall.
					for (const auto &f : s.foes) {
						if (f.kind != FoeKind::MOB || !f.seen || f.immune || dist(f.at, m.at) > 7) {
							continue;
						}
						const auto rank = [](const Foe &x) { return std::pair(dist(x.at, wall::HOME) > 3, x.hpPct); };
						if (c.intruder == nullptr || rank(f) < rank(*c.intruder)) {
							c.intruder = &f;
						}
					}
					break;
				}
			}
		}
	};

	// ---- the trigger nodes --------------------------------------------------------------------
	namespace on {
		inline bool always(const Ctx &) {
			return true;
		}
		inline bool pass(const Ctx &c) {
			return c.travel.go != Go::HOLD;
		}
		inline bool chest(const Ctx &c) {
			return c.w.region == Region::ALPHA && c.m->chests != 0 && c.phase == Phase::HOME;
		}
		inline bool user(const Ctx &c) {
			return c.user && c.w.region == Region::FIELD;
		}
		inline bool fightRoom(const Ctx &c) {
			return c.w.region == Region::ROOM && c.boss != nullptr;
		}
		inline bool inLine(const Ctx &c, Pt victim, Pt p) {
			const bool deep = isDeep(c.e->bossKind);
			return onLine(c.boss->at, victim, p, deep ? 9 : 8, deep);
		}
		/** In the way of what the boss shoots at the one it looks at. */
		inline bool line(const Ctx &c) {
			if (!fightRoom(c) || !c.boss->seen || c.boss->aims == 0 || c.boss->aims == c.m->id) {
				return false;
			}
			const Member* v = c.s->find(c.boss->aims);
			return v != nullptr && inLine(c, v->at, c.m->at);
		}
		inline bool hurt(const Ctx &c) {
			return c.boss != nullptr && c.m->id != c.r->tank && c.m->hpPct < 40 && !c.plug && dist(c.boss->at, c.m->at) <= 4;
		}
		/** Fighters follow the boss; on the march they step up to the common target when it is close. */
		inline bool reach(const Ctx &c) {
			if (c.focus == nullptr || !c.here || c.wallQuiet || c.focus->kind == FoeKind::VERSPEROTH) {
				return false;
			}
			// More fighters than places round the boss: the rest stays where it is, as long as the boss does.
			if (c.w.region == Region::ROOM && c.r->mem.at(c.m->id).slot >= static_cast<int32_t>(c.e->melee.size()) && dist(c.focus->at, c.e->bossAt) <= 2) {
				return false;
			}
			return dist(c.focus->at, c.m->at) <= (c.w.region == Region::ROOM ? 12 : 3) && dist(c.focus->at, c.m->at) > 1;
		}
		inline bool adjacent(const Ctx &c) {
			if (c.focus == nullptr || dist(c.focus->at, c.m->at) > 1) {
				return false;
			}
			// On the march as long as the group is there; a target that does not die is left behind.
			return c.w.region == Region::ROOM || (c.r->marching() && c.r->mem.at(c.m->id).node >= c.r->front - 1 && c.s->now - c.r->frontAt < 2 * c.r->t.nodeMs);
		}
		inline bool mine(const Ctx &c) {
			return c.mine != nullptr;
		}
		inline bool struck(const Ctx &c) {
			const bool leaves = c.travel.go == Go::THROUGH && dist(c.m->at, c.travel.at) <= 2; // out is quicker
			return c.w.region == Region::ROOM && Raid::struck(*c.s, c.m->at) && !leaves;
		}
		/** The boss follows the tank to where the tank should stand; it waits there for it. */
		inline bool pull(const Ctx &c) {
			return fightRoom(c) && c.boss->seen && c.boss->aims == c.m->id && c.boss->at != c.e->bossAt && dist(c.boss->at, c.m->at) <= 6;
		}
		// support
		inline bool feed(const Ctx &c) {
			return c.feeds;
		}
		inline bool give(const Ctx &c) {
			return c.gives.set();
		}
		inline bool shield(const Ctx &c) {
			return c.w.region == Region::ROOM && c.phase <= Phase::FIGHT && c.m->shieldReady && c.m->shield < c.r->t.shieldMin;
		}
		inline bool taunt(const Ctx &c) {
			if (!c.m->tauntReady) {
				return false;
			}
			for (const auto &f : c.s->foes) {
				if (f.seen && dist(f.at, c.m->at) <= 1 && f.aims != 0 && f.aims != c.m->id) {
					return true;
				}
			}
			return false;
		}
		inline bool mass(const Ctx &c) {
			return c.mass && c.m->massReady;
		}
		inline bool tankWard(const Ctx &c) {
			return c.wardIsTank;
		}
		inline bool ward(const Ctx &c) {
			return c.ward != 0;
		}
		// attack
		inline bool parasite(const Ctx &c) {
			return c.wallQuiet && c.parasite != nullptr;
		}
		inline bool holdFire(const Ctx &c) {
			return c.wallQuiet;
		}
		inline bool intruder(const Ctx &c) {
			return c.wallQuiet && c.intruder != nullptr && (c.m->role != Role::HEALER || (c.ward == 0 && !c.mass));
		}
		inline bool hidden(const Ctx &c) {
			return c.lastGround && dist(c.boss->at, c.m->at) <= 7;
		}
		inline bool focus(const Ctx &c) {
			return c.focus != nullptr && c.focus->seen && dist(c.focus->at, c.m->at) <= 7;
		}
		inline bool nearest(const Ctx &c) {
			return c.nearest != nullptr;
		}
		/** A healer hits each boss once, because the reward goes to whoever hurt it, and joins in while nobody needs it. */
		inline bool healerFree(const Ctx &c) {
			return focus(c) && c.ward == 0 && !c.mass && (c.m->mpPct >= 60 || !c.m->tagged);
		}
		inline bool healerNear(const Ctx &c) {
			return c.nearest != nullptr && c.ward == 0 && !c.mass && c.m->mpPct >= 60;
		}
	} // namespace on
	namespace act {
		inline void walk(Order &o, Pt p, int32_t slack) {
			o.go = Go::WALK;
			o.at = p;
			o.slack = slack;
		}
		inline void pass(const Ctx &c, Order &o) {
			o.go = c.travel.go;
			o.at = c.travel.at;
			o.slack = c.travel.slack;
			o.goWhy = c.travel.goWhy;
		}
		/** The tiles nobody but the fighters should come closer than. */
		inline int32_t offOf(const Ctx &c) {
			return c.e->bossKind == Boss::ABYSSADOR ? 5 : 3;
		}
		inline bool tooClose(const Ctx &c, Pt p) {
			return isDeep(c.e->bossKind) ? inBurst(c.boss->at, p) : dist(p, c.boss->at) < offOf(c);
		}
		inline bool goodSpot(const Ctx &c, Pt p) {
			if (!isMelee(c.m->role) && (tooClose(c, p) || dist(p, c.boss->at) > (isDeep(c.e->bossKind) ? 7 : 6))) {
				return false;
			}
			const Member* v = c.boss->seen && c.boss->aims != 0 && c.boss->aims != c.m->id ? c.s->find(c.boss->aims) : nullptr;
			return v == nullptr || !on::inLine(c, v->at, p);
		}
		/** The own place; when the boss has moved and it is no good any more, the closest free one of the room that is. */
		inline void place(const Ctx &c, Order &o) {
			// In warzones 4-6 the tank brings the boss to the middle of these places: nobody runs because it is on its way.
			const bool soon = on::fightRoom(c) && isDeep(c.e->bossKind) && dist(c.boss->at, c.e->bossAt) <= 4;
			if (!on::fightRoom(c) || soon || goodSpot(c, c.place)) {
				if (dist(c.m->at, c.place) > c.slack) {
					walk(o, c.place, c.slack);
				}
				return;
			}
			if (goodSpot(c, c.m->at)) {
				return;
			}
			Pt best;
			for (const auto &list : { c.e->shoot, c.e->heal }) {
				for (const Pt p : list) {
					if (goodSpot(c, p) && (!best.set() || dist(p, c.m->at) < dist(best, c.m->at)) && std::none_of(c.s->members.begin(), c.s->members.end(), [&](const Member &x) { return x.id != c.m->id && x.at == p; })) {
						best = p;
					}
				}
			}
			if (best.set()) {
				walk(o, best, 0);
			} else if (dist(c.m->at, c.boss->at) > 6) {
				walk(o, c.boss->at, 5);
			}
		}
		inline void hold(const Ctx &, Order &) { }
		inline void use(const Ctx &c, Order &o) {
			o.go = c.e->mech == Mech::VERSPEROTH ? Go::THROUGH : Go::USE;
			o.at = c.e->trigger;
		}
		inline void chest(const Ctx &c, Order &o) {
			for (size_t i = 0; i < c.h->encounters.size(); ++i) {
				if ((c.m->chests >> i) & 1) {
					o.go = Go::USE;
					o.at = c.h->encounters[i].chest;
					return;
				}
			}
		}
		inline void toFocus(const Ctx &c, Order &o) {
			// Two fighters never go for the same tile.
			Pt best;
			for (const Pt r : RING) {
				const Pt p { c.focus->at.x + r.x, c.focus->at.y + r.y, c.focus->at.z };
				const auto &had = c.r->claimed;
				if (!c.s->isFree(p) || std::find(had.begin(), had.end(), p) != had.end() || (best.set() && dist(p, c.m->at) >= dist(best, c.m->at))) {
					continue;
				}
				if (std::any_of(c.s->members.begin(), c.s->members.end(), [&](const Member &x) { return x.id != c.m->id && x.at == p; }) || std::any_of(c.s->foes.begin(), c.s->foes.end(), [&](const Foe &f) { return f.at == p; })) {
					continue;
				}
				best = p;
			}
			if (best.set()) {
				c.r->claimed.push_back(best);
				walk(o, best, 0);
				o.own = best;
			} else {
				place(c, o);
			}
		}
		/** Out of the line by the shortest way (one step, two in the wide part), towards the own place, never next to the boss. */
		inline void sidestep(const Ctx &c, Order &o) {
			const Member* v = c.s->find(c.boss->aims);
			Pt best;
			int32_t bestD = FAR_AWAY;
			const int32_t far1 = isDeep(c.e->bossKind) ? 3 : 2;
			for (int32_t dy = -far1; dy <= far1; ++dy) {
				for (int32_t dx = -far1; dx <= far1; ++dx) {
					const Pt p { c.m->at.x + dx, c.m->at.y + dy, c.m->at.z };
					const bool taken = std::any_of(c.s->members.begin(), c.s->members.end(), [&](const Member &x) { return x.at == p; });
					if (taken || !c.s->isFree(p) || !c.e->room.has(p) || (v != nullptr && on::inLine(c, v->at, p)) || (!isMelee(c.m->role) && tooClose(c, p)) || Raid::struck(*c.s, p)) {
						continue;
					}
					const int32_t d = 20 * dist(p, c.m->at) + dist(p, c.place) + (isMelee(c.m->role) ? 30 * dist(p, c.boss->at) : 0);
					if (d < bestD) {
						best = p;
						bestD = d;
					}
				}
			}
			if (best.set()) {
				walk(o, best, 0);
			}
		}
		/** Away from the boss: the place of the shooters that is farthest from it and still near. */
		inline void back(const Ctx &c, Order &o) {
			Pt best = c.place;
			int32_t bestV = -FAR_AWAY;
			const auto &list = c.w.region == Region::ROOM ? c.e->shoot : c.e->hold;
			for (const Pt p : list) {
				if (std::any_of(c.s->members.begin(), c.s->members.end(), [&](const Member &x) { return x.id != c.m->id && x.at == p; })) {
					continue;
				}
				const int32_t v = 2 * std::min(8, dist(p, c.boss->at)) - dist(p, c.m->at);
				if (v > bestV) {
					best = p;
					bestV = v;
				}
			}
			if (best != c.m->at) {
				walk(o, best, 0);
			}
		}
		inline void mine(const Ctx &c, Order &o) {
			o.go = Go::USE;
			o.at = c.mine->at;
		}
		/** To the closest tile that is not hit; the tank stays next to the boss if he can. */
		inline void dodge(const Ctx &c, Order &o) {
			Pt best;
			int32_t bestV = FAR_AWAY;
			const auto &had = c.r->claimed;
			for (const auto &[p, d] : Raid::flood(*c.s, c.m->at, 8, 220)) {
				if (d == 0 || Raid::struck(*c.s, p) || !c.e->room.has(p) || p == c.e->roomExit || std::find(had.begin(), had.end(), p) != had.end()) {
					continue;
				}
				if (std::any_of(c.s->members.begin(), c.s->members.end(), [&, at = p](const Member &x) { return x.at == at; }) || std::any_of(c.s->foes.begin(), c.s->foes.end(), [&, at = p](const Foe &f) { return f.at == at; })) {
					continue;
				}
				const bool holds = c.m->id == c.r->tank && c.boss != nullptr;
				const int32_t v = 10 * d + (holds ? 15 * std::max(0, dist(p, c.boss->at) - 1) : dist(p, c.place)) + (c.boss != nullptr && !isMelee(c.m->role) && tooClose(c, p) ? 8 : 0);
				if (v < bestV) {
					best = p;
					bestV = v;
				}
			}
			if (best.set()) {
				c.r->claimed.push_back(best);
				walk(o, best, 0);
				o.own = best;
			}
		}
		inline void outOfIt(const Ctx &c, Order &o) {
			dodge(c, o);
			o.rush = true;
		}
		inline void pull(const Ctx &c, Order &o) {
			if (c.m->at != c.e->tankAt) {
				walk(o, c.e->tankAt, 0);
			}
		}
		inline void feed(const Ctx &c, Order &o) {
			o.aid = Aid::FEED;
			o.aidAt = c.m->at;
		}
		inline void give(const Ctx &c, Order &o) {
			o.aid = Aid::GIVE;
			o.aidAt = c.gives;
		}
		inline void shield(const Ctx &, Order &o) {
			o.aid = Aid::SHIELD;
		}
		inline void taunt(const Ctx &, Order &o) {
			o.aid = Aid::TAUNT;
		}
		inline void mass(const Ctx &, Order &o) {
			o.aid = Aid::HEAL_MANY;
		}
		inline void ward(const Ctx &c, Order &o) {
			o.aid = Aid::HEAL_ONE;
			o.aidWho = c.ward;
		}
		inline void parasite(const Ctx &c, Order &o) {
			o.hit = Hit::TARGET;
			o.foe = c.parasite->id;
			o.noArea = true;
		}
		inline void intruder(const Ctx &c, Order &o) {
			o.hit = Hit::TARGET;
			o.foe = c.intruder->id;
			o.noArea = true;
		}
		inline void none(const Ctx &, Order &) { }
		inline void ground(const Ctx &c, Order &o) {
			o.hit = Hit::GROUND;
			o.area = c.boss->at;
		}
		inline void focus(const Ctx &c, Order &o) {
			o.hit = Hit::TARGET;
			o.foe = c.focus->id;
		}
		inline void nearest(const Ctx &c, Order &o) {
			o.hit = Hit::TARGET;
			o.foe = c.nearest->id;
		}
	} // namespace act

	/** What a role does everywhere. */
	inline Strategy baseStrategy(Role r) {
		Strategy s;
		s.move = {
			{ "chest", 102, on::chest, act::chest },
			{ "pass", 100, on::pass, act::pass },
			{ "use", 95, on::user, act::use },
			{ "place", 50, on::always, act::place },
		};
		s.aid = { { "feed", 95, on::feed, act::feed }, { "give", 40, on::give, act::give } };
		if (isMelee(r)) {
			s.move.push_back({ "reach", 60, on::reach, act::toFocus });
			s.move.push_back({ "stay_on_it", 58, on::adjacent, act::hold });
		}
		if (r != Role::TANK) {
			s.move.push_back({ "out_of_line", 80, on::line, act::sidestep });
			s.move.push_back({ "hurt_back", 70, on::hurt, act::back });
			s.move.push_back({ "mine", 96, on::mine, act::mine });
		} else {
			s.aid.push_back({ "taunt", 90, on::taunt, act::taunt });
		}
		if (r == Role::HEALER) {
			s.aid.push_back({ "mass_heal", 80, on::mass, act::mass });
			s.aid.push_back({ "heal_tank", 75, on::tankWard, act::ward });
			s.aid.push_back({ "heal", 60, on::ward, act::ward });
			s.hit = { { "focus", 70, on::healerFree, act::focus }, { "near", 50, on::healerNear, act::nearest } };
		} else {
			s.hit = { { "focus", 70, on::focus, act::focus }, { "near", 50, on::nearest, act::nearest } };
		}
		return s;
	}

	namespace on {
		/** Versperoth burns everything around it: fighters step back when they are hurt and wait for the heal. */
		inline bool versHurt(const Ctx &c) {
			return c.boss != nullptr && c.boss->kind == FoeKind::VERSPEROTH && c.m->hpPct < 55 && dist(c.boss->at, c.m->at) <= 3;
		}
		/** Between two appearances only the minions are there. */
		inline bool versAway(const Ctx &c) {
			return c.phase == Phase::TRIGGER && c.boss == nullptr && c.nearest != nullptr;
		}
	} // namespace on

	/** What changes for one boss: at its trigger and in its room. */
	inline Strategy bossStrategy(Role r, Boss b) {
		Strategy s;
		switch (b) {
			case Boss::DEATHSTRIKE:
				// Fire on one target at range 7 and a slowing beam: out of the line, otherwise everybody just hits it.
				break;
			case Boss::GNOMEVIL:
				s.hit.push_back({ "parasite", 95, on::parasite, act::parasite });
				s.hit.push_back({ "intruder", 92, on::intruder, act::intruder });
				s.hit.push_back({ "hold_fire", 90, on::holdFire, act::none });
				break;
			case Boss::ABYSSADOR:
				// First Versperoth, in a ring around its hole. The boss bursts around itself (radius 4: `offOf`) and is invisible at times.
				s.move.push_back({ "burned", 72, on::versHurt, act::back });
				if (r != Role::HEALER) {
					s.hit.push_back({ "minion", 80, on::versAway, act::nearest });
				}
				s.hit.push_back({ "hidden_boss", 85, on::hidden, act::ground });
				break;
			case Boss::BARON:
			case Boss::COUNT:
			case Boss::DUKE:
				// Whom to hit is decided per member (ownTarget). Everybody gets out of what is about to be struck, the tank
				// brings the boss to its place, and mages and druids live on the magic shield.
				s.move.push_back({ "dodge", 101, on::struck, act::outOfIt }); // also on the way out
				if (r == Role::TANK) {
					s.move.push_back({ "pull", 62, on::pull, act::pull });
				}
				if (r == Role::MAGE || r == Role::HEALER) {
					s.aid.push_back({ "shield", 88, on::shield, act::shield });
				}
				if (r == Role::BLOCKER && b == Boss::BARON) { // not where the boss is close: it would come to him
					s.aid.push_back({ "taunt", 90, on::taunt, act::taunt });
				}
				break;
		}
		return s;
	}

	inline const Strategy &strategyOf(Role role, Boss boss, bool atBoss) {
		static const auto all = [] {
			std::array<std::array<Strategy, BOSSES + 1>, ROLES> a;
			for (int32_t r = 0; r < ROLES; ++r) {
				const Strategy base = baseStrategy(static_cast<Role>(r));
				a[r][BOSSES] = { merged(base.move, {}), merged(base.aid, {}), merged(base.hit, {}) };
				for (int32_t b = 0; b < BOSSES; ++b) {
					const Strategy extra = bossStrategy(static_cast<Role>(r), static_cast<Boss>(b));
					a[r][b] = { merged(base.move, extra.move), merged(base.aid, extra.aid), merged(base.hit, extra.hit) };
				}
			}
			return a;
		}();
		return all[static_cast<size_t>(role)][atBoss ? static_cast<size_t>(boss) : BOSSES];
	}

} // namespace botboss
