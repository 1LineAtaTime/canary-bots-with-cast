/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

#pragma once

// ============================================================================
// bot_engine_impl.hpp — INTERNAL implementation header for libbot_engine.so.
//
// BOT_NAV_REALISM Phase 11 (module split). This holds the shared includes, the
// engine-local types/constants, and the `class BotEngine` declaration, so the
// engine can be built from several translation units that all compile into the
// SAME single .so — the hot-reload story is unchanged.
//
// This is NOT the ABI boundary. That is still bot_engine_interface.hpp, which
// the main binary sees. Nothing here is visible outside the .so, so adding a
// member to BotEngine is still not an ABI change.
//
// Translation units: bot_engine.cpp (core/nav/hunt/combat/...), bot_chat.cpp.
// ============================================================================

/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

#include "creatures/players/bot/bot_platform.hpp" // OS shims (POSIX/Win32); MUST be first
#include "creatures/players/bot/bot_engine_interface.hpp"
#include "creatures/players/bot/bot_audit_sink.hpp" // BOT_TEST_HARNESS Phase 2: main-binary NDJSON sink
#include "creatures/players/bot/bot_host.hpp" // #50: executable-side allocation of Tasks and Players
#include "creatures/players/bot/bot_chasecore.hpp" // #352 walk-list trims + hold band
#include "creatures/players/bot/bot_runawaycore.hpp" // Targets that run away or hide
#include "creatures/players/bot/bot_residentcore.hpp" // The residents of the starter islands
#include "creatures/players/bot/bot_pathcore.hpp" // BOT_NAV_REALISM Phase 2: dependency-free A* kernel
#include "creatures/players/bot/bot_yieldcore.hpp" // #166: step-aside search, shared with botnavsim
#include "creatures/players/bot/bot_navdump.hpp" // BOT_NAV_REALISM Phase 3: offline-sim map dump format
#include "creatures/players/bot/bot_zcore.hpp" // TRUE MULTI-FLOOR: dependency-free portal graph + z-route planner
#include "creatures/players/bot/bot_levelgate.hpp" // #344: rooms behind level doors (shared with botnavsim levelrooms)
#include "creatures/players/bot/bot_lookaheadcore.hpp" // #425: the look-ahead skip scan (shared with botnavsim lookahead)
#include "creatures/players/imbuements/imbuements.hpp"
#include "io/iologindata.hpp"
#include "creatures/creature.hpp"
#include "creatures/players/player.hpp"
#include "creatures/players/vocations/vocation.hpp"
#include "creatures/monsters/monster.hpp"
#include "creatures/monsters/monsters.hpp"
#include "creatures/npcs/npcs.hpp"
#include "creatures/npcs/npc.hpp" // Phase 8: live Npc instances (getName/getPosition) for approach anchors
#include "game/game.hpp"
#include "map/map.hpp"
#include "map/utils/astarnodes.hpp"
#include "map/spectators.hpp"
#include "items/tile.hpp"
#include "lib/logging/bot_log.hpp"
#include "lib/logging/logger.hpp"
#include "utils/tools.hpp"
#include "database/database.hpp"
#include "database/botpositionstore.hpp" // #284: hibernated positions
#include "database/botdatabasetasks.hpp" // bundle 6: dedicated bot-DB worker (was databasetasks.hpp)
#include "database/botguildstore.hpp" // #78: bot guilds, DB side (executable; polled, no callbacks)
#include "creatures/players/bot/bot_guildcore.hpp" // #78/#79: guild plan + sides (dependency-free)
#include "utils/const.hpp"
#include <charconv> // #401: botParseNpcTravel
#include "lua/creature/actions.hpp"
#include "lua/creature/movement.hpp"
#include "creatures/combat/spells.hpp"
#include "creatures/players/grouping/party.hpp"
#include "config/configmanager.hpp"
#include "items/weapons/weapon_formulas.hpp"
#include "items/weapons/weapons.hpp"
#include <unordered_set>
#include <queue>
#include <map> // #378 s_monkSpellCounts / s_monkPotionCounts
#include <deque> // BOT_PARTY_TRAIL_FOLLOW: LeaderTrail breadcrumb ring
#include <tuple>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include "creatures/interactions/chat/chat.hpp"
#include "creatures/interactions/chat/chat_channel.hpp"
#include "game/scheduling/dispatcher.hpp"
#include "creatures/players/bot/bot_core_compat.hpp" // the ONE place core API drift lives (Canary vs Crystal)
#include "creatures/players/bot/bot_efficiency.hpp" // Turns the bots of an event or raid let pass
#include "creatures/players/bot/bot_eventcore.hpp" // seasonal event strategies: dependency-free kernel
#include <numeric>  // std::iota (PERF_INVESTIGATION_2026-05-24 Phase B union-find)
#include <fstream>
#include <regex>
#include <chrono> // botMonoMs (JITTER FIX 2026-06-10)

// JITTER FIX 2026-06-10: OTSYS_TIME() returns a value cached once per dispatcher
// cycle — every duration measured with it inside one tick/task reads 0 (TICK_SLOW,
// PROCBOT_SLOW, WAKE_SLOW, HIB_SLOW and the Phase-A virtualTick budget were all
// structurally dead). Jitter instrumentation + the VT budget use this real
// monotonic clock instead; game-logic timestamps stay on the cached OTSYS_TIME().
static inline int64_t botMonoMs() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// State name lookup for BotAIState (used in logs, status, etc.)
static const char* botStateName(BotAIState state) {
	static const char* names[] = {
		"INACTIVE", "IDLE", "DWELLING", "COMBAT", "FLEEING", "TRAVELING", "PK_ATTACK", "HUNTING", "PARTY", "RESIDENT"
	};
	auto idx = static_cast<uint8_t>(state);
	return idx < std::size(names) ? names[idx] : "UNKNOWN";
}

static const char* huntPhaseName(HuntPhase phase) {
	static const char* names[] = { "PREPARING", "TRAVEL_TO", "PATROLLING", "LEAVING", "RESUPPLYING" };
	auto idx = static_cast<uint8_t>(phase);
	return idx < 5 ? names[idx] : "UNKNOWN";
}

static const char* poiTypeName(POIType type) {
	static const char* names[] = { "depot", "depot_outside", "temple", "boat", "shop", "npc" };
	auto idx = static_cast<uint8_t>(type);
	return idx < 6 ? names[idx] : "unknown";
}

// Debug stream helpers (used by castSpell and other call sites mid-file).
// Full definitions in the implementation block at end of file.
struct BotDebugCfg;
static const char* dirShort(Direction d) {
	switch (d) {
		case DIRECTION_NORTH: return "N";
		case DIRECTION_EAST:  return "E";
		case DIRECTION_SOUTH: return "S";
		case DIRECTION_WEST:  return "W";
		case DIRECTION_NORTHEAST: return "NE";
		case DIRECTION_NORTHWEST: return "NW";
		case DIRECTION_SOUTHEAST: return "SE";
		case DIRECTION_SOUTHWEST: return "SW";
		default: return "?";
	}
}
static const char* aoeAreaTypeName(AoeAreaType t) {
	switch (t) {
		case AoeAreaType::CIRCLE:       return "CIRCLE";
		case AoeAreaType::WAVE4:        return "WAVE4";
		case AoeAreaType::SQUAREWAVE5:  return "SQUAREWAVE5";
		case AoeAreaType::MELEE_CIRCLE: return "MELEE_CIRCLE";
		case AoeAreaType::BEAM5:        return "BEAM5";
		case AoeAreaType::RING:         return "RING";
	}
	return "?";
}

// Returns the element resistance percentage for a creature against a combat type.
// 0 = neutral, 100 = immune, -10 = 10% weakness, 50 = 50% reduction.
// For non-monsters (players), returns 0 (no element resistance).
// While a raid member strikes in the Dangerous Depths, fire counts as useless: it heals half of what lives there.
inline bool s_raidNoFire = false;
static int32_t getElementResistance(const std::shared_ptr<Creature>& creature, CombatType_t combatType) {
	if (s_raidNoFire && combatType == COMBAT_FIREDAMAGE) return 100;
	if (creature->isImmune(combatType)) return 100;
	auto monster = creature->getMonster();
	if (monster) {
		auto& elementMap = monster->getMonsterType()->info.elementMap;
		auto it = elementMap.find(combatType);
		if (it != elementMap.end()) return it->second;
	}
	return 0;
}

// ============================================================================
// Lua Spell/Rune File Parser — extracts combat metadata at init
// ============================================================================

struct ParsedSpellMeta {
	std::string words;
	CombatType_t combatType = COMBAT_NONE;
	bool isAoe = false;
	std::string areaPattern;          // primary arg to createCombatArea — e.g. "AREA_SHORTWAVE3"
	std::string diagonalAreaPattern;  // optional second arg — e.g. "AREADIAGONAL_WAVE4"
	bool usesSkillFormula = false;
	bool isChain = false;  // has a CALLBACK_PARAM_CHAINVALUE: jumps on to further creatures
	int32_t chainHop = 0;  // hop distance its getChainValue returns (the largest one in the file)
	int32_t chainFirst = 0; // how far away the first target may be, when that is not the hop distance
	double minMlCoef = 0, maxMlCoef = 0;
	double minConst = 0, maxConst = 0;
	// #358: the onGetFormulaValues body as expressions (botEvalSpellFormula). Empty = not parseable
	// (helper-computed damage such as the monk `damage` locals) -> the coefficient estimate is used.
	std::vector<std::pair<std::string, std::string>> formulaLocals; // `local x = expr`, in order
	std::string formulaMin, formulaMax;                             // the returned min / max
	// #358: condition-only damage spells (utori *: Ignite, Electrify, Curse, Envenom, Holy Flash,
	// Inflict Wound). No CALLBACK_PARAM_, so they used to be dropped; the damage is the condition's.
	bool isDot = false;
	double dotTotal = 0;                          // sum of |addDamage| over the whole condition
	double dotDurationMs = 0;                     // sum of count x interval: how long it takes to land
	ConditionType_t dotCondition = CONDITION_NONE;
};

// #358: evaluates one formula expression from a spell script (+ - * / parentheses, numbers and the
// named variables). Returns false on anything else (math.*, function calls), never throws.
bool botEvalSpellFormula(const std::string& expr, const std::unordered_map<std::string, double>& vars, double& out);

// #358: every engine spell cast goes through here (all bot TUs call it instead of
// g_spells().playerSaySpell). On TALKACTION_BREAK it counts the cast per base vocation + words
// (params such as `exura sio "name"` stripped) and, at most once per 10 min, logs
// `[SPELL_CASTS] window=<s> total=<n> <VOC>:<words>=<n> ...` -- the coverage acceptance signal.
TalkActionResult_t botSaySpell(const std::shared_ptr<Player>& player, std::string& words);
// Pads and portals of the boss raid that bots walk round (merged with the event tiles, bot_event.cpp).
void botSetRaidAvoidTiles(std::vector<Position> tiles);

// #378: a spell the engine knows and could have cast was not cast this time, and why. Rate-limited per
// (spell, why) across all bots: botSpellSkipDue counts the skip and returns the count to print (> 0) when
// a `[SPELL_SKIP] spell='<words>' why=<why> n=<skips since the last line> bot=... lvl=... <detail>` line
// is due (one per BOT_SPELL_SKIP_EVERY_MS), else 0, so the caller formats only lines that print. The
// detail is the latest instance. n counts EVALUATIONS (a bot with nothing to cast re-evaluates every
// tick), not lost casts. Keys are the two pointers: pass the same `spell` / `why` storage at a site.
// Callers only report the spells #378 found silent (exori gran con, utori *, utevo grav san, exura gran
// sio) and only gates a fair run should explain -- never "below the spell's level" or "own cooldown".
uint32_t botSpellSkipDue(const char* spell, const char* why);
inline constexpr int64_t BOT_SPELL_SKIP_EVERY_MS = 60000;

// #378: [MONK_STATS] inputs written by other TUs (bot_monk.cpp prints and resets them):
// casts per spell words by any monk (botSaySpell) and need-potion drinks per item id (maybeNeedPotion).
inline std::map<std::string, uint32_t> s_monkSpellCounts;
inline std::map<uint16_t, uint32_t> s_monkPotionCounts;

// #410: when each bot last said something out loud (guid -> OTSYS_TIME ms). hibernateBot reads it to
// tell a pending NPC reply (npclib NpcHandler:say answers through addEvent(SayEvent, 1000 ms), a
// message table up to ~1 s more) from a dialogue that has merely kept its focus. Every bot say in
// the engine goes through botSayLocal so no site is missed. Dispatcher thread only.
inline std::unordered_map<uint32_t, int64_t> s_botLastSayMs;
inline void botSayLocal(const std::shared_ptr<Player>& p, const std::string& text) {
	if (!p) return;
	s_botLastSayMs[p->getGUID()] = OTSYS_TIME();
	g_game().internalCreatureSay(p, TALKTYPE_SAY, text, /*ghostMode=*/false);
}

// Every bot turn goes through botTurn. A creature has four facings only. A turn packet (0x6B)
// with a diagonal (4-7) leaves the official 15.x client without a sprite for that creature, and it
// crashes the next time it draws the map (null sprite info; OTClient ignores it). Stock code never
// turns to a diagonal (Game::internalMoveItem checks DIRECTION_DIAGONAL_MASK), but getDirectionTo
// returns one, so a diagonal becomes east / west the way a diagonal step faces (Map::moveCreature)
// and DIRECTION_NONE is no turn. [MOVE] 60s turnDiag= counts the remapped turns.
inline uint32_t s_move60sTurnDiag = 0;
inline Direction botFacing(Direction dir) {
	switch (dir) {
		case DIRECTION_NORTHEAST:
		case DIRECTION_SOUTHEAST:
			return DIRECTION_EAST;
		case DIRECTION_NORTHWEST:
		case DIRECTION_SOUTHWEST:
			return DIRECTION_WEST;
		default:
			return dir;
	}
}
inline bool botTurn(const std::shared_ptr<Creature> &c, Direction dir) {
	if (!c || dir > DIRECTION_LAST) {
		return false; // DIRECTION_NONE: same tile, nothing to face
	}
	const Direction face = botFacing(dir);
	if (face != dir) {
		++s_move60sTurnDiag;
	}
	return g_game().internalCreatureTurn(c, face);
}

struct ParsedRuneMeta {
	uint16_t runeId = 0;
	CombatType_t combatType = COMBAT_NONE;
	bool isAoe = false;
	std::string areaPattern;
	std::string diagonalAreaPattern;
	double minMlCoef = 0, maxMlCoef = 0;
	double minConst = 0, maxConst = 0;
	bool pzLock = false; // rune:setPzLocked(true): casting it PZ-locks the caster (field, wall and bomb runes, paralyze)
};

// Source-of-truth area matrix, parsed from data/scripts/lib/register_spells.lua.
// Each AREA_<name> declaration is loaded once at engine init; spells reference these
// by name through ResolvedSpell::cardinalMatrix / diagonalMatrix pointers.
//
// Cell values:
//   0 = not in spell area
//   1 = hit tile
//   2 = anchor marker for RING-style spells (e.g. AREA_RING1_BURST3, AREA_BALANCED_BRAWL).
//       Treated as NOT a hit (the caster's tile / hole center).
//   3 = anchor marker for everything else. IS a hit (the spell's center tile, the target
//       tile for needDirection waves).
//
// centerRow/centerCol = location of the anchor marker ({2} or {3}) in the matrix.
// maxForwardExtent / maxSideExtent = farthest hit tile from the anchor, used to derive
//   the spectator scan radius dynamically (replaces the hardcoded scanRadius=5 in
//   countAoeTargets, which silently truncated AREA_WAVE10 and other large patterns).
struct AreaMatrix {
	std::vector<std::vector<uint8_t>> cells;
	int32_t centerRow = 0;
	int32_t centerCol = 0;
	int32_t maxRowExtent = 0;
	int32_t maxColExtent = 0;
	uint8_t anchorValue = 3;  // 2 or 3
};

static CombatType_t parseCombatType(const std::string& str) {
	if (str.find("PHYSICALDAMAGE") != std::string::npos) return COMBAT_PHYSICALDAMAGE;
	if (str.find("FIREDAMAGE") != std::string::npos) return COMBAT_FIREDAMAGE;
	if (str.find("EARTHDAMAGE") != std::string::npos) return COMBAT_EARTHDAMAGE;
	if (str.find("ENERGYDAMAGE") != std::string::npos) return COMBAT_ENERGYDAMAGE;
	if (str.find("ICEDAMAGE") != std::string::npos) return COMBAT_ICEDAMAGE;
	if (str.find("HOLYDAMAGE") != std::string::npos) return COMBAT_HOLYDAMAGE;
	if (str.find("DEATHDAMAGE") != std::string::npos) return COMBAT_DEATHDAMAGE;
	return COMBAT_NONE;
}

static AoeAreaType areaPatternToType(const std::string& pat) {
	if (pat.find("SQUARE1X1") != std::string::npos) return AoeAreaType::MELEE_CIRCLE;
	if (pat.find("RING") != std::string::npos) return AoeAreaType::RING; // AREA_RING<N>_BURST<M> — has empty inner hole
	if (pat.find("SQUAREWAVE") != std::string::npos) return AoeAreaType::SQUAREWAVE5;
	if (pat.find("WAVE") != std::string::npos) return AoeAreaType::WAVE4;
	if (pat.find("BEAM") != std::string::npos) return AoeAreaType::BEAM5;
	return AoeAreaType::CIRCLE;
}

// For AREA_RING<innerName>_BURST<burstName>: returns innerName+1 (Chebyshev exclusion bound).
// Returns 0 for non-RING patterns (no inner hole — default for CIRCLE/WAVE/BEAM/SQUARE).
// The "+1" matches the actual array geometry: AREA_RING1_BURST3 has a 3x3 empty center
// (tiles at Chebyshev<=1), so the smallest hit tile is at Chebyshev==2 == innerName+1.
static int32_t areaPatternToInnerSize(const std::string& pat) {
	std::regex ringRe("RING(\\d+)");
	std::smatch m;
	if (std::regex_search(pat, m, ringRe)) {
		return std::stoi(m[1].str()) + 1;
	}
	return 0;
}

static int32_t areaPatternToSize(const std::string& pat) {
	// AREA_RING<inner>_BURST<burst>: outer Chebyshev bound is burst+1 (matches actual array geometry).
	// For AREA_RING1_BURST3 (9x9 with 3x3 hole): burst=3, outer Chebyshev bound = 4.
	std::smatch m;
	std::regex burstRe("BURST(\\d+)");
	if (std::regex_search(pat, m, burstRe)) {
		return std::stoi(m[1].str()) + 1;
	}
	// Extract trailing digits from patterns like AREA_CIRCLE5X5, AREA_WAVE4, AREA_BEAM7
	std::regex sizeRe("(\\d+)(?:X\\d+)?\\s*[,)]");
	if (std::regex_search(pat, m, sizeRe)) {
		return std::stoi(m[1].str());
	}
	// Fallback: parse the area constant name
	if (pat.find("1X1") != std::string::npos) return 1;
	if (pat.find("2X2") != std::string::npos) return 2;
	if (pat.find("3X3") != std::string::npos) return 3;
	if (pat.find("4X4") != std::string::npos) return 4;
	if (pat.find("5X5") != std::string::npos) return 5;
	if (pat.find("6X6") != std::string::npos) return 6;
	// Waves/beams: AREA_WAVE4 = depth 4, AREA_BEAM7 = depth 7
	std::regex numRe("(\\d+)$");
	std::string name = pat;
	if (std::regex_search(name, m, numRe)) {
		return std::stoi(m[1].str());
	}
	return 3; // default
}

// Parse data/scripts/lib/register_spells.lua for AREA_<name> = { { ... }, { ... }, ... }
// declarations. Returns a map keyed by area name (e.g. "AREA_SHORTWAVE3") → AreaMatrix.
// Robust to:
//   - trailing commas after rows or after the last row
//   - blank lines / comments interleaved
//   - whitespace variation in indentation
//   - identifiers without AREA_ prefix (e.g. CrossBeamArea3X2) — still parsed, just unused
//   - matrices with {2} caster marker instead of {3} (RING-style)
//   - matrices with neither {2} nor {3} → center defaulted to geometric middle (rare)
// Uses a simple line-by-line state machine — no nested brace counting needed because
// the file is well-formatted (each row on its own line).
static std::unordered_map<std::string, AreaMatrix> parseLuaAreaMatrices(const std::string& filePath) {
	std::unordered_map<std::string, AreaMatrix> result;
	std::ifstream file(filePath);
	if (!file.is_open()) {
		botlog::warn("[BotEngine] Could not open {} — area matrix lookup disabled", filePath);
		return result;
	}

	std::regex declRe("^\\s*([A-Za-z_][A-Za-z0-9_]*)\\s*=\\s*\\{\\s*(?:--.*)?$");
	std::regex rowRe("^\\s*\\{([^}]*)\\}");          // captures inside of one row
	std::regex closeRe("^\\s*\\}");                  // closing brace of the matrix

	std::string line;
	std::string currentName;
	std::vector<std::vector<uint8_t>> currentRows;
	bool collecting = false;

	auto finalizeMatrix = [&]() {
		if (currentName.empty() || currentRows.empty()) {
			currentName.clear();
			currentRows.clear();
			collecting = false;
			return;
		}
		AreaMatrix m;
		m.cells = currentRows;
		// Locate anchor: prefer {3} (spell center for most patterns), fall back to {2} (RING caster).
		// If neither is present (rare), default the center to the geometric middle.
		bool found = false;
		for (size_t r = 0; r < m.cells.size() && !found; ++r) {
			for (size_t c = 0; c < m.cells[r].size() && !found; ++c) {
				if (m.cells[r][c] == 3) {
					m.centerRow = (int32_t)r;
					m.centerCol = (int32_t)c;
					m.anchorValue = 3;
					found = true;
				}
			}
		}
		if (!found) {
			for (size_t r = 0; r < m.cells.size() && !found; ++r) {
				for (size_t c = 0; c < m.cells[r].size() && !found; ++c) {
					if (m.cells[r][c] == 2) {
						m.centerRow = (int32_t)r;
						m.centerCol = (int32_t)c;
						m.anchorValue = 2;
						found = true;
					}
				}
			}
		}
		if (!found) {
			m.centerRow = (int32_t)m.cells.size() / 2;
			m.centerCol = m.cells.empty() ? 0 : (int32_t)m.cells[0].size() / 2;
			m.anchorValue = 0;
		}
		// Compute extent — farthest hit tile from anchor in row/col axes.
		// Used by countAoeTargets to derive scanRadius (matrix-driven, not hardcoded).
		for (size_t r = 0; r < m.cells.size(); ++r) {
			for (size_t c = 0; c < m.cells[r].size(); ++c) {
				uint8_t v = m.cells[r][c];
				if (v != 1 && v != 3) continue;
				int32_t dr = std::abs((int32_t)r - m.centerRow);
				int32_t dc = std::abs((int32_t)c - m.centerCol);
				if (dr > m.maxRowExtent) m.maxRowExtent = dr;
				if (dc > m.maxColExtent) m.maxColExtent = dc;
			}
		}
		result[currentName] = std::move(m);
		currentName.clear();
		currentRows.clear();
		collecting = false;
	};

	auto parseRow = [](const std::string& body) -> std::vector<uint8_t> {
		std::vector<uint8_t> row;
		std::string tok;
		for (char ch : body) {
			if (ch == ',' || ch == ' ' || ch == '\t') {
				if (!tok.empty()) {
					try { row.push_back((uint8_t)std::stoi(tok)); } catch (...) {}
					tok.clear();
				}
			} else if (ch >= '0' && ch <= '9') {
				tok += ch;
			}
			// ignore everything else (comments, etc.)
		}
		if (!tok.empty()) {
			try { row.push_back((uint8_t)std::stoi(tok)); } catch (...) {}
		}
		return row;
	};

	while (std::getline(file, line)) {
		std::smatch m;
		if (!collecting) {
			if (std::regex_search(line, m, declRe)) {
				currentName = m[1].str();
				currentRows.clear();
				collecting = true;
			}
			continue;
		}
		// In collecting state. A row line, then eventually a close-brace line.
		if (std::regex_search(line, m, rowRe)) {
			currentRows.push_back(parseRow(m[1].str()));
			continue;
		}
		if (std::regex_search(line, m, closeRe)) {
			finalizeMatrix();
			continue;
		}
		// Comment / blank line — ignore and stay in collecting state.
	}
	// In case file ends without a trailing close-brace (shouldn't happen, defensive).
	if (collecting) finalizeMatrix();

	return result;
}

static std::unordered_map<std::string, ParsedSpellMeta> parseLuaSpellFiles(const std::string& dir) {
	std::unordered_map<std::string, ParsedSpellMeta> result;
	namespace fs = std::filesystem;
	if (!fs::exists(dir)) return result;

	std::regex combatTypeRe("COMBAT_PARAM_TYPE\\s*,\\s*(COMBAT_\\w+)");
	// Capture both the cardinal area (group 1) and optional diagonal area (group 2)
	// from createCombatArea(AREA_X) or createCombatArea(AREA_X, AREADIAGONAL_X).
	std::regex areaRe("createCombatArea\\s*\\(\\s*(AREA_\\w+)(?:\\s*,\\s*([A-Za-z_][A-Za-z0-9_]*))?");
	// Fallback: some spells pass AREA_ constants via wrapper functions (e.g. energy_wave.lua)
	std::regex areaFallbackRe("[,(]\\s*(AREA_\\w+)");
	std::regex wordsRe("spell:words\\s*\\(\\s*\"([^\"]+)\"");
	std::regex callbackRe("CALLBACK_PARAM_(\\w+)");
	// Match maglevel coefficient patterns in onGetFormulaValues:
	// Patterns: (maglevel * X) + Y  or  maglevel * X  (with optional surrounding parens/ops)
	std::regex mlMinRe("local\\s+min\\s*=.*(?:maglevel|magicLevel|magLevel)\\s*\\*\\s*([\\d.]+).*?\\+\\s*([\\d.]+)");
	std::regex mlMaxRe("local\\s+max\\s*=.*(?:maglevel|magicLevel|magLevel)\\s*\\*\\s*([\\d.]+).*?\\+\\s*([\\d.]+)");
	// getChainValue: "return <targets>, <hop distance>, <backtracking>"
	std::regex chainRe("return\\s+[^,\\n]+,\\s*(\\d+)\\s*,\\s*(?:true|false)");
	std::regex chainFirstRe("return\\s+[^,\\n]+,\\s*\\d+\\s*,\\s*(?:true|false)\\s*,\\s*(?:true|false)\\s*,\\s*(\\d+)");
	// Simpler patterns without constant: maglevel * X (no + constant)
	std::regex mlMinSimpleRe("local\\s+min\\s*=.*(?:maglevel|magicLevel|magLevel)\\s*\\*\\s*([\\d.]+)");
	std::regex mlMaxSimpleRe("local\\s+max\\s*=.*(?:maglevel|magicLevel|magLevel)\\s*\\*\\s*([\\d.]+)");

	for (const auto& entry : fs::directory_iterator(dir)) {
		if (!entry.is_regular_file() || entry.path().extension() != ".lua") continue;
		std::ifstream file(entry.path());
		if (!file.is_open()) continue;
		std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

		ParsedSpellMeta meta;
		std::smatch m;

		// Combat type
		if (!std::regex_search(content, m, combatTypeRe)) continue;
		meta.combatType = parseCombatType(m[1].str());
		if (meta.combatType == COMBAT_NONE) continue;

		// Spell words
		if (!std::regex_search(content, m, wordsRe)) continue;
		meta.words = m[1].str();

		// Area (optional — if present, it's an AoE spell)
		if (std::regex_search(content, m, areaRe)) {
			meta.isAoe = true;
			meta.areaPattern = m[1].str();
			if (m.size() > 2 && m[2].matched) {
				meta.diagonalAreaPattern = m[2].str();
			}
		} else if (std::regex_search(content, m, areaFallbackRe)) {
			// Wrapper function pattern: createCombat(AREA_BEAM8, ...) → createCombatArea(area)
			meta.isAoe = true;
			meta.areaPattern = m[1].str();
		}

		// Formula type
		if (std::regex_search(content, m, callbackRe)) {
			std::string cb = m[1].str();
			if (cb == "SKILLVALUE") {
				meta.usesSkillFormula = true;
			}
		} else {
			// #358: no callback = condition-only spell (Ignite, Electrify, Curse, Envenom, Holy Flash,
			// Inflict Wound). Kept as a damage-over-time option when the condition carries damage;
			// anything else (no addDamage) is still skipped.
			static const std::regex condRe(R"RX(Condition\s*\(\s*(CONDITION_\w+))RX");
			// the count may be `math.random(7, 11)` (Holy Flash): match the call whole
			static const std::regex dmgRe(R"RX(addDamage\s*\(\s*(math\.random\s*\([^)]*\)|[^,]+?)\s*,\s*(\d+)\s*,\s*(-?[\d.]+)\s*\))RX");
			static const std::regex rndRe(R"RX(math\.random\s*\(\s*(\d+)\s*,\s*(\d+)\s*\))RX");
			std::smatch cm;
			if (!std::regex_search(content, cm, condRe)) continue;
			const std::string cname = cm[1].str();
			ConditionType_t ct = CONDITION_NONE;
			if (cname == "CONDITION_FIRE") ct = CONDITION_FIRE;
			else if (cname == "CONDITION_ENERGY") ct = CONDITION_ENERGY;
			else if (cname == "CONDITION_POISON") ct = CONDITION_POISON;
			else if (cname == "CONDITION_CURSED") ct = CONDITION_CURSED;
			else if (cname == "CONDITION_DAZZLED") ct = CONDITION_DAZZLED;
			else if (cname == "CONDITION_BLEEDING") ct = CONDITION_BLEEDING;
			else if (cname == "CONDITION_FREEZING") ct = CONDITION_FREEZING;
			else if (cname == "CONDITION_DROWN") ct = CONDITION_DROWN;
			if (ct == CONDITION_NONE) continue;
			double total = 0, durationMs = 0;
			for (auto it = std::sregex_iterator(content.begin(), content.end(), dmgRe); it != std::sregex_iterator(); ++it) {
				// stod throws on a malformed number: one odd script must not abort the whole load
				try {
					const std::string cnt = (*it)[1].str();
					double n = 0;
					std::smatch rm;
					if (std::regex_search(cnt, rm, rndRe)) {
						n = (std::stod(rm[1].str()) + std::stod(rm[2].str())) / 2.0;
					} else {
						n = std::stod(cnt);
					}
					total += n * std::abs(std::stod((*it)[3].str()));
					durationMs += n * std::stod((*it)[2].str());
				} catch (...) {
				}
			}
			if (!(total > 0) || !std::isfinite(total)) continue;
			meta.isDot = true;
			meta.dotTotal = total;
			meta.dotDurationMs = std::isfinite(durationMs) ? durationMs : 0;
			meta.dotCondition = ct;
			result[meta.words] = meta;
			continue;
		}

		// #358: keep the formula itself so the engine can score every spell with its own numbers
		// (the coefficient regex below cannot tell exori ico from exori gran ico: both SKILLVALUE).
		{
			auto fpos = content.find("function onGetFormulaValues");
			auto epos = fpos == std::string::npos ? std::string::npos : content.find("\nend", fpos);
			// `return formulaFunction(player, level, maglevel)` (energy beam/wave): follow the call
			// into the file's own helper and read that body instead.
			if (fpos != std::string::npos && epos != std::string::npos) {
				static const std::regex callRe(R"RX(return\s+(\w+)\s*\()RX");
				std::smatch fm;
				const std::string outer = content.substr(fpos, epos - fpos);
				if (std::regex_search(outer, fm, callRe)) {
					const auto hpos = content.find("function " + fm[1].str() + "(");
					const auto hend = hpos == std::string::npos ? std::string::npos : content.find("\nend", hpos);
					if (hpos != std::string::npos && hend != std::string::npos) {
						fpos = hpos;
						epos = hend;
					}
				}
			}
			if (fpos != std::string::npos && epos != std::string::npos) {
				// File-level numeric constants first (`local SPELL_BASE_POWER = 50`, the monk scripts):
				// unindented `local NAME = <number>` lines only, so the formula can read them by name.
				{
					static const std::regex constRe(R"RX(^local\s+(\w+)\s*=\s*(-?[\d.]+)\s*(--.*)?$)RX");
					std::istringstream all(content);
					std::string cl;
					std::smatch km;
					while (std::getline(all, cl)) {
						if (!cl.empty() && cl.back() == '\r') cl.pop_back(); // CRLF files
						if (std::regex_match(cl, km, constRe)) meta.formulaLocals.emplace_back(km[1].str(), km[2].str());
					}
				}
				std::istringstream body(content.substr(fpos, epos - fpos));
				static const std::regex localRe(R"RX(^\s*local\s+(\w+)\s*=\s*(.+?)\s*$)RX");
				static const std::regex retRe(R"RX(^\s*return\s+(.+?)\s*(--.*)?$)RX");
				std::string ln;
				std::smatch lm;
				while (std::getline(body, ln)) {
					if (!ln.empty() && ln.back() == '\r') ln.pop_back();
					if (const auto c = ln.find("--"); c != std::string::npos && ln.find("return") == std::string::npos) ln.resize(c);
					if (std::regex_search(ln, lm, localRe)) {
						meta.formulaLocals.emplace_back(lm[1].str(), lm[2].str());
					} else if (std::regex_search(ln, lm, retRe)) {
						// split on the top-level comma: `return -(a, ...) * 1.28, -(b) * 1.28`
						const std::string r = lm[1].str();
						int depth = 0;
						for (size_t i = 0; i < r.size(); ++i) {
							if (r[i] == '(') ++depth;
							else if (r[i] == ')') --depth;
							else if (r[i] == ',' && depth == 0) {
								meta.formulaMin = r.substr(0, i);
								meta.formulaMax = r.substr(i + 1);
								break;
							}
						}
					}
				}
			}
		}

		// Chain spells carry no area, so they resolve as single-target; the flag tells the PvP
		// bystander check that they are not.
		if (content.find("CALLBACK_PARAM_CHAINVALUE") != std::string::npos) {
			meta.isChain = true;
			for (auto it = std::sregex_iterator(content.begin(), content.end(), chainRe); it != std::sregex_iterator(); ++it) {
				meta.chainHop = std::max(meta.chainHop, static_cast<int32_t>(std::stoi((*it)[1].str())));
			}
			if (meta.chainHop <= 0) meta.chainHop = 3;
			meta.chainFirst = meta.chainHop;
			if (std::smatch first; std::regex_search(content, first, chainFirstRe)) {
				meta.chainFirst = std::stoi(first[1].str());
			}
		}

		// Damage coefficients (maglevel-based spells only)
		if (!meta.usesSkillFormula) {
			if (std::regex_search(content, m, mlMinRe)) {
				meta.minMlCoef = std::stod(m[1].str());
				meta.minConst = std::stod(m[2].str());
			} else if (std::regex_search(content, m, mlMinSimpleRe)) {
				meta.minMlCoef = std::stod(m[1].str());
				meta.minConst = 0;
			}
			if (std::regex_search(content, m, mlMaxRe)) {
				meta.maxMlCoef = std::stod(m[1].str());
				meta.maxConst = std::stod(m[2].str());
			} else if (std::regex_search(content, m, mlMaxSimpleRe)) {
				meta.maxMlCoef = std::stod(m[1].str());
				meta.maxConst = 0;
			}
		}

		result[meta.words] = meta;
	}
	return result;
}

static std::unordered_map<uint16_t, ParsedRuneMeta> parseLuaRuneFiles(const std::string& dir) {
	std::unordered_map<uint16_t, ParsedRuneMeta> result;
	namespace fs = std::filesystem;
	if (!fs::exists(dir)) return result;

	std::regex combatTypeRe("COMBAT_PARAM_TYPE\\s*,\\s*(COMBAT_\\w+)");
	std::regex areaRe("createCombatArea\\s*\\(\\s*(AREA_\\w+)(?:\\s*,\\s*([A-Za-z_][A-Za-z0-9_]*))?");
	std::regex areaFallbackRe("[,(]\\s*(AREA_\\w+)");
	std::regex runeIdRe("rune:runeId\\s*\\(\\s*(\\d+)");
	std::regex pzLockRe("setPzLocked\\s*\\(\\s*true");
	std::regex mlMinRe("local\\s+min\\s*=.*(?:maglevel|magicLevel|magLevel)\\s*\\*\\s*([\\d.]+).*?\\+\\s*([\\d.]+)");
	std::regex mlMaxRe("local\\s+max\\s*=.*(?:maglevel|magicLevel|magLevel)\\s*\\*\\s*([\\d.]+).*?\\+\\s*([\\d.]+)");
	std::regex mlMinSimpleRe("local\\s+min\\s*=.*(?:maglevel|magicLevel|magLevel)\\s*\\*\\s*([\\d.]+)");
	std::regex mlMaxSimpleRe("local\\s+max\\s*=.*(?:maglevel|magicLevel|magLevel)\\s*\\*\\s*([\\d.]+)");

	for (const auto& entry : fs::directory_iterator(dir)) {
		if (!entry.is_regular_file() || entry.path().extension() != ".lua") continue;
		std::ifstream file(entry.path());
		if (!file.is_open()) continue;
		std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

		ParsedRuneMeta meta;
		std::smatch m;

		if (!std::regex_search(content, m, combatTypeRe)) continue;
		meta.combatType = parseCombatType(m[1].str());
		if (meta.combatType == COMBAT_NONE) continue;

		if (!std::regex_search(content, m, runeIdRe)) continue;
		meta.runeId = static_cast<uint16_t>(std::stoi(m[1].str()));
		meta.pzLock = std::regex_search(content, pzLockRe);

		if (std::regex_search(content, m, areaRe)) {
			meta.isAoe = true;
			meta.areaPattern = m[1].str();
			if (m.size() > 2 && m[2].matched) {
				meta.diagonalAreaPattern = m[2].str();
			}
		} else if (std::regex_search(content, m, areaFallbackRe)) {
			meta.isAoe = true;
			meta.areaPattern = m[1].str();
		}

		if (std::regex_search(content, m, mlMinRe)) {
			meta.minMlCoef = std::stod(m[1].str());
			meta.minConst = std::stod(m[2].str());
		} else if (std::regex_search(content, m, mlMinSimpleRe)) {
			meta.minMlCoef = std::stod(m[1].str());
			meta.minConst = 0;
		}
		if (std::regex_search(content, m, mlMaxRe)) {
			meta.maxMlCoef = std::stod(m[1].str());
			meta.maxConst = std::stod(m[2].str());
		} else if (std::regex_search(content, m, mlMaxSimpleRe)) {
			meta.maxMlCoef = std::stod(m[1].str());
			meta.maxConst = 0;
		}

		result[meta.runeId] = meta;
	}
	return result;
}

// Resolved spell: dynamically built from server registry + Lua parsing
struct ResolvedSpell {
	std::string words;
	CombatType_t combatType = COMBAT_NONE;
	int32_t range = 0;           // from server Spell API
	uint32_t level = 0;          // from server Spell API
	uint32_t magicLevel = 0;     // from server Spell API
	bool needDirection = false;  // from server Spell API
	bool isAoe = false;
	AoeAreaType aoeAreaType = AoeAreaType::CIRCLE;
	int32_t aoeAreaSize = 3;     // for RING: outer Chebyshev bound (burstName+1); for CIRCLE: radius; for WAVE/BEAM: depth
	int32_t aoeInnerSize = 0;    // for RING: inner Chebyshev exclusion (innerName+1); 0 = no inner hole (default for non-RING)
	int32_t minTargets = 2;
	bool usesSkillFormula = false;
	double avgMlCoef = 0;        // (minCoef + maxCoef) / 2
	double avgConst = 0;         // (minConst + maxConst) / 2
	uint16_t spellId = 0;        // for cooldown checks
	SpellGroup_t group = SPELLGROUP_NONE;
	SpellGroup_t secondaryGroup = SPELLGROUP_NONE;
	// Source-of-truth area matrices from register_spells.lua. When non-null, the
	// engine uses matrix lookup (isInAreaMatrix) for hit prediction instead of
	// the AoeAreaType case dispatch — exact match to the server's actual area.
	const AreaMatrix* cardinalMatrix = nullptr;
	const AreaMatrix* diagonalMatrix = nullptr;
	std::string areaPatternName;  // diagnostic — what AREA_<name> this spell uses
	uint32_t cooldownMs = 0;      // server spell cooldown (own id), from the Spell registry
	// "Ultimate" AoE: an area attack spell whose own cooldown is >= ULT_AOE_MIN_COOLDOWN_MS. In PvE
	// it is cast only on >= botUltAoeMinMonsters monsters in its real area; vs players, no limit.
	bool isUltimateAoe = false;
	// #358 additions (see ParsedSpellMeta). needTarget AoE (Divine Grenade) is centred on the target.
	bool needTarget = false;
	std::vector<std::pair<std::string, std::string>> formulaLocals;
	std::string formulaMin, formulaMax;
	bool isDot = false;
	double dotTotal = 0;
	double dotDurationMs = 0;
	ConditionType_t dotCondition = CONDITION_NONE;
	bool isChain = false;         // Combat chain spell (parsed): splashes although it is "single-target"
	int32_t chainHop = 0;         // chain hop distance (square query around each link)
	bool chainFromTarget = false; // the chain starts at the target (needTarget), else at the caster
	int32_t chainFirst = 0;       // from the caster: how far away the first target may be (0 = not known)
};

// #358: the share of a DoT's payload that lands before the target dies, the bot taking `strikePer2s` off
// it every 2 s attack slot (anyone else's damage only shortens that, so this is an upper bound). utori
// flam spends 75 s delivering its 1125: on a 1500 HP monster a level-300 sorcerer kills in ~5 s and the
// burn lands ~7 % of it. No strike estimate or no duration -> the whole payload.
inline double botDotDeliveredShare(double durationMs, double targetHp, double strikePer2s) {
	if (!(durationMs > 0) || !(strikePer2s > 0) || !(targetHp > 0)) return 1.0;
	return std::clamp(targetHp / strikePer2s * 2000.0 / durationMs, 0.0, 1.0);
}

// Data-driven "ultimate" AoE threshold (bot_data.cpp buildSpellTables). In 15.25 this selects exactly
// exevo gran mas vis/flam (MS) and exevo gran mas frigo/tera (ED): 40 s own cooldown + 40 s "focus"
// group, CIRCLE5X5/6X6 self-centred. The other >=40 s attack spells (utori *, exori gran pug,
// exori gran ico at 30 s) are single-target, so isAoe already excludes them.
inline constexpr uint32_t ULT_AOE_MIN_COOLDOWN_MS = 40000;

// #197: ultimates the cooldown/area predicate cannot see. Spiritual Outburst (the monk's WoD
// revelation spell, 425 mana, 24 s) is a 6-target chain, so it parses as single-target with a
// sub-40 s cooldown. Same PvE gate (botUltAoeMinMonsters monsters in reach), same [ULT_AOE] lines.
inline bool isExplicitUltimateAoe(const std::string& words) {
	return words == "exori gran mas nia";
}

// Resolved rune: dynamically built from Lua parsing + server rune registry
struct ResolvedRune {
	uint16_t runeId = 0;
	CombatType_t combatType = COMBAT_NONE;
	bool isAoe = false;
	bool pzLock = false; // crystal #52: casting it PZ-locks the caster (ParsedRuneMeta::pzLock)
	double avgMlCoef = 0;
	double avgConst = 0;
	const AreaMatrix* cardinalMatrix = nullptr;
	const AreaMatrix* diagonalMatrix = nullptr;
};

// Maps POI type to city route destination name
static const char* poiTypeToRouteName(POIType type) {
	switch (type) {
		case POIType::DEPOT:
		case POIType::DEPOT_OUTSIDE: return "depot";
		case POIType::TEMPLE: return "temple";
		case POIType::BOAT: return "boat";
		case POIType::SHOP: return "shop";
		case POIType::NPC: return "npc";
		// WATER deliberately falls through to "": a shoreline has no city route, so the walk
		// is the scoped planner's job. The caller MUST clear pendingNavDest itself when this
		// returns "" — it only overwrites on a non-empty name, so a stale destination from the
		// previous walk would otherwise be inherited.
		default: return "";
	}
}

// Real Tibia healing formula: random value between min and max based on level + magic level
// Each spell has coefficients from the server's actual spell scripts
struct RealHealSpell {
	int32_t level;       // minimum level required
	std::string name;    // spell words
	int32_t cd;          // cooldown in seconds
	// Formula: min = level * lvlCoefMin + magicLevel * mlCoefMin + baseMin
	//          max = level * lvlCoefMax + magicLevel * mlCoefMax + baseMax
	double lvlCoefMin, mlCoefMin, baseMin;
	double lvlCoefMax, mlCoefMax, baseMax;

	int32_t calcHeal(int32_t playerLevel, int32_t magicLevel) const {
		int32_t minHeal = static_cast<int32_t>(playerLevel * lvlCoefMin + magicLevel * mlCoefMin + baseMin);
		int32_t maxHeal = static_cast<int32_t>(playerLevel * lvlCoefMax + magicLevel * mlCoefMax + baseMax);
		if (maxHeal <= minHeal) return minHeal;
		return minHeal + (std::rand() % (maxHeal - minHeal + 1));
	}
};

// ============================================================================
// Time-of-day population curve: config.lua botPopulationTimeOfDay / botPopulationHourlyPct /
// botPopulationMinOnline / botPopulationStepPerMin (BOT_POPULATION_CONFIG_KEYS). Off by default, and
// off is the scheduler as it always was: every loaded bot active.
// ============================================================================

// Each of the 24 entries is a percent of the loaded bots for that hour (server local time). An hour
// holds its value; its last BOT_POP_RAMP_MINUTES ramp linearly into the next hour's value, so the
// online count never steps on the hour. A malformed curve (not 24 numbers 0..100) reads as 100 %
// everywhere and is reported once per distinct string.
inline constexpr int BOT_POP_RAMP_MINUTES = 30;
// `/cavebot schedule hour <0-23>` test hook: a fake hour instead of the wall clock (-1 = wall clock).
inline int32_t s_popFakeHour = -1;

struct BotPopulationCurve {
	std::array<int32_t, 24> pct {};
	bool ok = false;
};

inline BotPopulationCurve parseBotPopulationCurve(const std::string &csv) {
	BotPopulationCurve curve;
	size_t n = 0;
	size_t pos = 0;
	while (pos <= csv.size()) {
		const size_t comma = csv.find(',', pos);
		const std::string tok = csv.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
		const auto first = tok.find_first_not_of(" \t");
		if (first == std::string::npos || n >= 24) {
			return curve;
		}
		const auto last = tok.find_last_not_of(" \t");
		const std::string num = tok.substr(first, last - first + 1);
		if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos || num.size() > 3) {
			return curve;
		}
		const int32_t v = std::stoi(num);
		if (v > 100) {
			return curve;
		}
		curve.pct[n++] = v;
		if (comma == std::string::npos) {
			break;
		}
		pos = comma + 1;
	}
	curve.ok = (n == 24);
	return curve;
}

// Percent of the loaded bots wanted at hour:minute.
inline int32_t botPopulationPercent(const BotPopulationCurve &curve, int hour, int minute) {
	if (!curve.ok) {
		return 100;
	}
	hour = ((hour % 24) + 24) % 24;
	const int32_t cur = curve.pct[hour];
	const int32_t next = curve.pct[(hour + 1) % 24];
	const int32_t intoRamp = minute - (60 - BOT_POP_RAMP_MINUTES);
	if (intoRamp <= 0) {
		return cur;
	}
	return cur + (next - cur) * intoRamp / BOT_POP_RAMP_MINUTES;
}

// The time-of-day target for `loaded` registered bots: max(floor, loaded * percent / 100), capped at
// `loaded`. Shared by doPopulationManagement and `/cavebot schedule status`.
struct BotPopulationTarget {
	int hour = 0;
	int minute = 0;
	bool fakeHour = false;
	bool curveOk = false;
	int32_t pct = 100;
	int32_t floor = 0;
	int32_t target = 0;
};

// Every BedItem::canUse test for the pillow tile `bedPos` of house `houseId`, plus a sleeping
// sprite for `sex` (-1 = any). Defined in bot_house.cpp; `why` (optional) names the failed test.
bool botBedLogoutGate(const Position& bedPos, uint32_t houseId, int32_t sex, bool premium, const char** why);

inline BotPopulationTarget botPopulationTarget(uint32_t loaded) {
	BotPopulationTarget t;
	const time_t rawTime = std::time(nullptr);
	const struct tm* timeInfo = std::localtime(&rawTime);
	t.hour = timeInfo ? timeInfo->tm_hour : 0;
	t.minute = timeInfo ? timeInfo->tm_min : 0;
	if (s_popFakeHour >= 0) {
		t.hour = s_popFakeHour;
		t.minute = 0;
		t.fakeHour = true;
	}
	const BotPopulationCurve curve = parseBotPopulationCurve(g_configManager().getString(BOT_POPULATION_HOURLY_PCT));
	t.curveOk = curve.ok;
	t.pct = botPopulationPercent(curve, t.hour, t.minute);
	const int32_t total = static_cast<int32_t>(loaded);
	t.floor = std::clamp(static_cast<int32_t>(g_configManager().getNumber(BOT_POPULATION_MIN_ONLINE)), 0, total);
	t.target = std::clamp(std::max(t.floor, total * t.pct / 100), 0, total);
	return t;
}

// #341: the door classes of getDoorTable() (data/libs/tables/doors.lua), by what each one's door
// action does for a bot. See BotEngine::doorAdmitsBot.
enum class BotDoorKind : uint8_t { NONE = 0, KEY_LOCKED, KEY, CUSTOM, QUEST, LEVEL };
// #344: a botLevel for the door BFS that admits every door (the static view of the map-wide layers).
inline constexpr uint32_t BOT_DOOR_GATE_OFF = UINT32_MAX;
// #344: flood budget per level-door side of the level-gate index (bot_levelgate.hpp). Offline
// (`botnavsim levelrooms`, p341 world dump): 8k -> 56 gated rooms / 366 ms, 20k -> 49 / 698 ms,
// 50k -> 46 / 1.9 s. A side over the budget counts as WORLD (never refused).
inline constexpr uint32_t LEVEL_GATE_FLOOD_BUDGET = 20000;
// #344: how long a hop the gated door BFS refused stays excluded for that bot, and how far the bot may
// have moved from where it was refused for the exclusion to still apply.
inline constexpr int64_t DOOR_GATE_HOP_TTL_MS = 10 * 60 * 1000;
inline constexpr int32_t DOOR_GATE_HOP_RADIUS = 40;

// Equipment loadout data (loaded from data/bot/authored/equipment.csv)
struct BotEquipment {
	uint16_t head = 0;
	uint16_t armor = 0;
	uint16_t legs = 0;
	uint16_t feet = 0;
	uint16_t weapon = 0; // DB slot_right → CONST_SLOT_LEFT (weapon hand)
	uint16_t shield = 0; // DB slot_left → CONST_SLOT_RIGHT (shield hand)
	uint16_t backpack = 0; // DB slot_backpack → CONST_SLOT_BACKPACK
};

// #197: the harmony amulet every monk bot wears from level 8 (no charges, no decay).
inline constexpr uint16_t ITEM_BOT_MONK_AMULET = 50195;

// #197: monk band rows name ONE item of a same-band family; the bot's guid picks its member, so a
// crowd of monks does not wear the identical robe. Families: the four level-200 element robes
// (leaf/magma/energy/ice 50277-50280) and the level-300 claws (falcon sai 50161 / inferniarch 50250).
inline void applyMonkGearVariants(BotEquipment& eq, uint32_t guid) {
	if (eq.armor >= 50277 && eq.armor <= 50280) {
		eq.armor = static_cast<uint16_t>(50277 + guid % 4);
	}
	if (eq.weapon == 50161 || eq.weapon == 50250) {
		eq.weapon = (guid % 2) == 0 ? 50161 : 50250;
	}
}

// BotEngine — concrete implementation of IBotEngine, compiled into libbot_engine.so
// ---- BOT_NAV_REALISM Phase 5: named cache instrumentation (types) ----
// Per-name hit/miss/cost stats for the engine's TTL-cached queries — the *visibility* half of the
// playerbots AI_VALUE pattern. The counters themselves are BotEngine members (see botCacheHit /
// botCacheMiss below): a file-scope static here would give every translation unit its own copy and
// silently fork the stats once the engine spans several TUs.
enum class BotCacheId : uint8_t { Spectators = 0, WalkObserved = 1, COUNT = 2 };

static constexpr const char* kBotCacheNames[] = { "spectators", "walk-observed" };
struct BotCacheStat {
	uint64_t hits = 0;    // served from cache (TTL still valid)
	uint64_t misses = 0;  // recomputed
	uint64_t totalUs = 0; // cumulative recompute cost
	uint64_t worstUs = 0; // slowest single recompute
};
static inline uint64_t botMonoUs() {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

// ---- #395 BOTCOST cost buckets: WHY a processBot call was expensive ----
// processBot's timer (ProcTimer, bot_tick.cpp) points s_botCostAcc at a per-call scratch for the
// length of the call; a BotCostScope around an existing big call adds its SELF time (its time minus
// the scopes nested inside it) to one bucket. Whatever no scope claimed is BCB_OTHER (the state
// machine itself), so the buckets of one call sum to the call. Outside processBot (virtual sim,
// admin jobs, heal, the wake loop) s_botCostAcc is null and a scope costs one load and a branch.
// Dispatcher thread only, like s_tickBodyStartMs; `inline` (never `static`) so every engine TU
// shares the one pointer. No allocation anywhere on this path.
enum BotCostBucket : uint8_t {
	BCB_PATH = 0, // A* kernel: botJitterPath, botGetPathMatchingCond (goTo/goToWide), the #166 blocker probe
	BCB_ZPLAN,    // zPlanFullRoute: the portal-graph planner
	BCB_FC,       // handleFloorChange: the floor-change state machine
	BCB_SPECT,    // spectator scans: the 600 ms spectator cache refresh, the walk-observed scan
	BCB_TARGET,   // hunt target scan: scanAndAttackMonster, hasNearbyReachableTargets
	BCB_COMBAT,   // the fight states: doCombat, doFleeing, doPKAttack (doSelfDefense's scan is `spect` + `other`)
	BCB_WP,       // followWaypoints, followCityRoute
	BCB_RECOVER,  // waypoint recovery: recoverUnreachableWp, recoverOffFloorWp, findNearestRecoveryRoute, recoverStrandedBot
	BCB_CHAT,     // tryEmitChat
	BCB_PARTY,    // #410: the party state machine (doParty: follow, party hunt roles, trail, spread, AoE reposition)
	BCB_POI,      // #410: IDLE POI pick + walk start (selectNextPOI incl. the _npc_visit planner, beginPoiWalk,
	              //       the planScopedWalk / goToClosest start of a POI walk)
	BCB_OTHER,    // the rest of processBot (no scope claimed it)
	BCB_COUNT
};
inline constexpr const char* kBotCostBucketNames[BCB_COUNT] = { "path", "zplan", "fc", "spect", "target", "combat", "wp",
	"recover", "chat", "party", "poi", "other" };
struct BotCostAcc {
	uint32_t us[BCB_COUNT] {}; // self time, microseconds
	uint32_t n[BCB_COUNT] {};  // scopes entered (BCB_OTHER: processBot calls)
	void add(const BotCostAcc& o) {
		for (size_t i = 0; i < BCB_COUNT; i++) {
			us[i] += o.us[i];
			n[i] += o.n[i];
		}
	}
};
inline BotCostAcc* s_botCostAcc = nullptr; // the processBot call in flight; null = record nothing
inline uint64_t s_botCostChildUs = 0;      // time claimed by scopes at the current nesting level
inline bool s_botCostBucketsOn = true;     // `/cavebot botcost buckets on|off` (A/B; resets to on at engine load)
struct BotCostScope {
	BotCostAcc* acc;
	uint64_t t0 = 0;
	uint64_t outerChild = 0;
	BotCostBucket k = BCB_OTHER;
	explicit BotCostScope(BotCostBucket b) : acc(s_botCostAcc) {
		if (!acc) return;
		k = b;
		outerChild = s_botCostChildUs;
		s_botCostChildUs = 0;
		t0 = botMonoUs();
	}
	BotCostScope(const BotCostScope&) = delete;
	BotCostScope& operator=(const BotCostScope&) = delete;
	~BotCostScope() {
		if (!acc) return;
		const uint64_t el = botMonoUs() - t0;
		const uint64_t self = el > s_botCostChildUs ? el - s_botCostChildUs : 0;
		acc->us[k] += static_cast<uint32_t>(std::min<uint64_t>(self, UINT32_MAX));
		acc->n[k]++;
		s_botCostChildUs = outerChild + el;
	}
};
// A site that already times itself (the Phase 5 cache instrumentation) credits its own measurement:
// no extra clock read. Same self-time rule: the enclosing scope does not count it again.
inline void botCostCredit(BotCostBucket k, uint64_t us) {
	if (BotCostAcc* acc = s_botCostAcc) {
		acc->us[k] += static_cast<uint32_t>(std::min<uint64_t>(us, UINT32_MAX));
		acc->n[k]++;
		s_botCostChildUs += us;
	}
}


// ============================================================================
// PERF STRESS HARNESS: continuous tick telemetry
// ============================================================================
//
// The engine already logs OUTLIERS ([TICK_SLOW] >150ms, [GAP_SLOW] >500ms) and already
// attributes them well ([PROCBOT_SLOW] names the bot, [ZPLAN_SLOW] the z-planner, and the
// dispatcher's own [CYCLE_SLOW] names the task plus dbsync=/await=). What is missing is the
// DISTRIBUTION -- you cannot regression-gate on a count of warnings, because that count is
// bimodal and dominated by LXC scheduler noise.
//
// Two instruments close that gap:
//
//  1. Fixed-bucket histograms. O(1), allocation-free, one array increment per tick.
//     Percentiles are interpolated from bucket edges, so the tail is coarse -- which is fine:
//     the question is "did p95 move from 40ms to 90ms", not "is it 41 or 44".
//
//  2. A CPU-time clock alongside the wall clock for the tick body. This is the important one.
//     A 3.6s tick body at 9% process CPU on a 2-core host with loadavg ~6.85 is equally
//     consistent with (a) the tick genuinely computing, (b) the tick BLOCKED on a synchronous
//     call, and (c) the tick merely PREEMPTED by co-tenant load. Wall clock alone cannot tell
//     them apart, and guessing wrong sends the investigation the wrong way -- "buy more cores"
//     versus "fix an engine bug". With both clocks:
//         body_wall ~= body_cpu                -> computing; the phase register names it
//         body_wall >> body_cpu, dbsync > 0    -> blocked on sync DB (this IS reachable from
//                                                 tick(): doPopulationManagement -> activateBot
//                                                 -> db.storeQuery)
//         body_wall >> body_cpu, dbsync == 0   -> preempted by the host
//
// CLOCK_THREAD_CPUTIME_ID is the correct clock, not CLOCK_PROCESS_CPUTIME_ID: tick() always runs
// on the single serial dispatcher thread (Game::botStartTickLoop registers it as a cycleEvent,
// TaskGroup::Serial) and the engine never fans work out to the thread pool. The process clock
// would fold in the DB task pool, network threads and async workers, contaminating body_cpu with
// unrelated work and destroying exactly the discrimination above.
// The clock itself lives in bot_platform.hpp: Linux keeps clock_gettime verbatim,
// Windows falls back to GetThreadTimes (~15.6ms quantised -- see the note there).
static inline uint64_t botThreadCpuUs() {
	return botPlatformThreadCpuUs();
}

// ---- Tick deadline for tier 3-5 work (operator priority order) ----
//
// Priority, highest first: server internals > player-related server internals > awake bots WITHIN
// visible distance > awake bots outside it > hibernated bots. Tiers 3-5 may be pushed to the next
// tick; tiers 1-2 may not. The server must never freeze and players must never feel one.
//
// The z-planner is tier 3-4 work that could run half a second inside a 100ms tick, blocking tiers
// 1-2 for its whole duration. The count budget (BOT_AWAKE_PATHFIND_PER_TICK_*) decides WHOSE TURN
// comes first; it cannot bound how long any single bot runs. This does.
//
// Deliberately NOT exempting observed bots. The count budget exempts them, correctly -- being
// visible earns a place at the FRONT of the bot queue. It must not earn the right to HOLD the
// tick: an observed bot running its plan to completion freezes the very player watching it, and
// everyone else, because tiers 1-2 outrank every bot. Deferring costs that bot one tick (~100ms),
// which nobody perceives. Observed bots go first, never longer.
inline int64_t s_tickBodyStartMs = 0;        // stamped at the top of BotEngine::tick
inline uint64_t s_zPlanDeferrals = 0;        // cumulative, for [ZPLAN_DEFER]
inline int64_t s_zPlanDeferLogMs = 0;
// Consecutive deferrals per bot. If this climbs, work is being STARVED rather than merely paced --
// that is the "bots look frozen" failure mode, and it is meant to be visible as a number here
// rather than something noticed in game.
// Value is {consecutive deferrals, last-deferred ms}. The timestamp is what makes the reported
// count honest: an entry is only cleared when that bot's plan PASSES the gate, so a bot that
// defers and then hibernates (or simply stops planning) keeps its entry until it wakes and plans
// again. Measured live: 95 entries against 61 awake bots -- bounded, but it reads as "95 bots are
// stuck right now", which is exactly the wrong impression for the one signal that is supposed to
// distinguish pacing from starvation. Stale entries are pruned on report instead of hooking every
// lifecycle exit, which would be more places to forget.
struct ZDeferStreak {
	uint32_t count = 0;
	int64_t lastMs = 0;
};
inline std::unordered_map<uint32_t, ZDeferStreak> s_zPlanDeferStreak;
inline uint32_t s_zPlanDeferWorstStreak = 0;
inline uint32_t s_zPlanDeferWorstGuid = 0;
// Only a bot that deferred within this window counts as "currently deferring".
inline constexpr int64_t Z_DEFER_STALE_MS = 5000;

// Don't START a plan once the tick has already spent this long. Chosen against measured cost: a
// plan now runs well under 100ms typically, with a ~500ms tail, so a tick that has already used
// 30ms cannot afford one. Tune from [ZPLAN_DEFER] and [TICK_SLOW] together -- if deferrals climb
// while tick bodies stay small, the budget is too tight.
inline constexpr int64_t Z_PLAN_TICK_BUDGET_MS = 30;

// How long ONE search may run once started. The entry gate above cannot bound this: a plan that
// begins just under the tick budget still runs to completion, and one measured live at 3284ms did
// exactly that. 15ms sits above the Z_PLAN_SLOW_MS warn line, so a healthy plan never trips it and
// only the pathological tail is cut.
inline constexpr int64_t Z_PLAN_SEARCH_BUDGET_MS = 15;

// Bucket upper bounds in ms (roughly Fibonacci, then coarse past 1s). A sample lands in the
// first bucket whose bound it does not exceed; anything above the last bound lands in the
// overflow bucket, so the array is one longer than this list.
inline constexpr int64_t kPerfBucketBoundsMs[] = {
	0, 1, 2, 3, 5, 8, 13, 21, 34, 55, 89, 144, 233, 377, 610, 1000, 1600, 2600, 4200
};
inline constexpr size_t kPerfBucketCount = std::size(kPerfBucketBoundsMs) + 1;

struct BotPerfHist {
	uint64_t buckets[kPerfBucketCount] = {};
	uint64_t count = 0;
	uint64_t sumUs = 0;   // microsecond resolution so sub-ms phases still sum meaningfully
	int64_t worstUs = 0;

	void addUs(int64_t us) {
		const int64_t ms = us / 1000;
		size_t i = 0;
		while (i < std::size(kPerfBucketBoundsMs) && ms > kPerfBucketBoundsMs[i]) {
			i++;
		}
		buckets[i]++;
		count++;
		sumUs += static_cast<uint64_t>(us < 0 ? 0 : us);
		if (us > worstUs) {
			worstUs = us;
		}
	}

	// Interpolated percentile in ms. Returns the UPPER bound of the bucket the requested rank
	// falls in -- deliberately pessimistic, and stable across runs, which is what a regression
	// gate needs. The overflow bucket reports the observed worst instead of "infinity".
	[[nodiscard]] int64_t pctileMs(double p) const {
		if (count == 0) {
			return 0;
		}
		const uint64_t target = static_cast<uint64_t>(static_cast<double>(count) * p);
		uint64_t seen = 0;
		for (size_t i = 0; i < kPerfBucketCount; i++) {
			seen += buckets[i];
			if (seen >= target) {
				return (i < std::size(kPerfBucketBoundsMs))
					? kPerfBucketBoundsMs[i]
					: worstUs / 1000;
			}
		}
		return worstUs / 1000;
	}

	[[nodiscard]] double meanMs() const {
		return count ? (static_cast<double>(sumUs) / static_cast<double>(count) / 1000.0) : 0.0;
	}
};

// The nine tick-top phases that carried no timing at all, plus the per-bot loop and the two that
// already had ad-hoc timers (kept here so one dump shows the whole tick). Order matches the call
// order in BotEngine::tick so the dump reads top to bottom.
enum class BotTickPhase : uint8_t {
	LivenessCfg = 0, StaleParties, LeaderTrails, PartyInvites, PartyAssembly, AmbientRoam,
	PendingReplies, PopulationMgmt, AnchorsRefresh, VirtualTick, BotLoop, FlushNavEvents,
	TeamLoot, // runs right after LeaderTrails; last here because the others are used by number
	COUNT
};
inline constexpr const char* kBotTickPhaseNames[] = {
	"liveness_cfg", "stale_parties", "leader_trails", "party_invites", "party_assembly",
	"ambient_roam", "pending_replies", "population_mgmt", "anchors_refresh", "virtual_tick",
	"bot_loop", "flush_nav_events", "team_loot"
};
static_assert(std::size(kBotTickPhaseNames) == static_cast<size_t>(BotTickPhase::COUNT),
	"phase name table must track BotTickPhase");

// Worst individual ticks in the window, kept so a dump can name the phase that dominated the
// spike rather than only reporting that a spike happened. Tiny fixed ring; no allocation.
struct BotPerfWorstTick {
	int64_t bodyWallMs = 0;
	int64_t bodyCpuMs = 0;
	int64_t phaseMs = 0;
	uint8_t phase = 0;
	uint32_t awake = 0;
};
inline constexpr size_t kPerfWorstTicks = 8;

struct BotPerfStats {
	// Window bookkeeping
	int64_t windowStartMs = 0;
	uint64_t ticks = 0;

	// Dual-clock body, plus the wall-clock companions.
	BotPerfHist bodyWall, bodyCpu, gapWall, virtualTickWall, flushNavWall;

	// Per-phase WALL only. Per-phase CPU was considered and cut: a blocking phase already shows
	// as a wall spike in that phase against a flat body_cpu, so the extra clock_gettime calls
	// per tick would buy no additional discriminating power.
	BotPerfHist phase[static_cast<size_t>(BotTickPhase::COUNT)];

	BotPerfWorstTick worst[kPerfWorstTicks] = {};

	// Counters. Deliberately few: hibernate/wake totals and the state mix are already emitted
	// every 300ms by the Lua hibernation monitor ("500 bots: hibernated=477 awake=23, 1 real
	// players"), which collect.py scrapes -- duplicating them in C++ would add fields to keep in
	// sync for no new information. Only wakesTeleport is here, because the burst is engine-side
	// and has no Lua counterpart.
	uint64_t wakesTeleport = 0;
	uint64_t budgetServed = 0, budgetDeferred = 0, budgetObservedExempt = 0;
	uint64_t tickSlowCrossings = 0, gapSlowCrossings = 0;

	// Gauges, sampled ~1Hz
	int64_t lastGaugeMs = 0;
	uint32_t gaugeAwake = 0, gaugeHibernated = 0, gaugeAnchors = 0, gaugeProbes = 0;
	uint32_t gaugeRealPlayers = 0;

	void reset() {
		*this = BotPerfStats {};
	}

	void noteWorst(int64_t bodyWallMs, int64_t bodyCpuMs, uint8_t ph, int64_t phMs, uint32_t awake) {
		size_t minIdx = 0;
		for (size_t i = 1; i < kPerfWorstTicks; i++) {
			if (worst[i].bodyWallMs < worst[minIdx].bodyWallMs) {
				minIdx = i;
			}
		}
		if (bodyWallMs > worst[minIdx].bodyWallMs) {
			worst[minIdx] = BotPerfWorstTick { bodyWallMs, bodyCpuMs, phMs, ph, awake };
		}
	}
};

// RAII wall timer for one tick phase. Reads the steady clock twice; at a 100ms cadence the
// extra reads per tick are tens of microseconds per second.
struct BotPhaseTimer {
	BotPerfHist &h;
	int64_t &outUs;
	uint64_t start;
	BotPhaseTimer(BotPerfHist &hist, int64_t &out) :
		h(hist), outUs(out), start(botMonoUs()) { }
	~BotPhaseTimer() {
		outUs = static_cast<int64_t>(botMonoUs() - start);
		h.addUs(outUs);
	}
};

// Whole-bot count from a percentage config key (density caps, concurrency caps). Stateless, so a
// per-TU copy is harmless.
static inline uint32_t pctOfBotTotal(const ConfigKey_t pctKey) {
	const double pct = g_configManager().getFloat(pctKey);
	const double total = static_cast<double>(g_configManager().getNumber(BOT_PLAYERS_ONLINE));
	const double bots = pct * total / 100.0 + 1e-3;
	return bots <= 0.0 ? 0 : static_cast<uint32_t>(bots);
}

// ============================================================================
// Roam curve: with the time-of-day population on (botPopulationTimeOfDay), the ambient-roam
// limits (botRoamTargetPerCluster, botRoamMaxTotal, botRoamReserveSlots) and the near-player wake
// density caps (inner/mid/outer) scale by the hour's fraction = hour target / loaded bots (loaded =
// botPlayersOnline whenever the DB holds that many). A positive limit never scales below 1, so a town
// always keeps one roamer and one wake slot per ring; 0 stays 0 (botRoamMaxTotal 0 = no limit, outer
// cap 0 = band mode). Refreshed once a second by BotEngine::updateRoamCurve (bot_roam.cpp) from
// doPopulationManagement. Curve off: `on` is false and every accessor below returns exactly the
// expression it replaced, so behaviour is byte-identical. A lowered limit only stops NEW roamers and
// wakes: a roamer already out keeps its session and leaves through the normal session_ttl walk-off
// (off-screen first), so nobody is pulled off a player's screen.
// ============================================================================
struct BotRoamCurve {
	bool on = false;
	int hour = 0;
	int minute = 0;
	bool fakeHour = false;
	int32_t pct = 100;
	int32_t target = 0;
	uint32_t loaded = 0;
	double frac = 1.0;
	int64_t perCluster = 0;  // scaled botRoamTargetPerCluster (still min()'d with the reserve)
	int64_t maxTotal = 0;
	int64_t reserve = 0;
	std::array<uint32_t, 3> caps = { 0, 0, 0 };  // scaled density inner / mid / outer limits
};
inline BotRoamCurve s_roamCurve;
inline int64_t s_roamCurveNextMs = 0;
inline int64_t s_roamCurveLogMs = 0;

// A configured limit scaled by the hour's fraction: <= 0 unchanged, otherwise at least 1; a full
// hour (frac >= 1) returns the configured value itself.
inline int64_t botRoamCurveScale(int64_t base, double frac) {
	if (base <= 0 || frac >= 1.0) {
		return base;
	}
	return std::max<int64_t>(1, std::llround(static_cast<double>(base) * frac));
}

inline int64_t botRoamReserveSlotsNow() {
	return s_roamCurve.on ? s_roamCurve.reserve : g_configManager().getNumber(BOT_ROAM_RESERVE_SLOTS);
}
inline int64_t botRoamTargetPerClusterNow() {
	return s_roamCurve.on ? s_roamCurve.perCluster : g_configManager().getNumber(BOT_ROAM_TARGET_PER_CLUSTER);
}
inline int64_t botRoamMaxTotalNow() {
	return s_roamCurve.on ? s_roamCurve.maxTotal : g_configManager().getNumber(BOT_ROAM_MAX_TOTAL);
}
// ring 0/1/2 = inner/mid/outer; pctKey is that ring's *_LIMIT_PCT key (used as is when the curve is off).
static inline uint32_t botDensityLimitNow(int ring, const ConfigKey_t pctKey) {
	return s_roamCurve.on ? s_roamCurve.caps[ring] : pctOfBotTotal(pctKey);
}

// ============================================================================
// Engine-local constants and pure helpers (BOT_NAV_REALISM Phase 11).
//
// These were anonymous-namespace blocks inside bot_engine.cpp. They are shared
// by several engine modules, and anonymous-namespace symbols have internal
// linkage — which is exactly what made the first bot_liveness carve-out fail to
// compile. Hoisted here so any engine translation unit can use them.
//
// Everything below is STATELESS (constants + pure functions), so the per-TU copy
// an anonymous namespace in a header produces is harmless. The two mutable
// debug-override vars that used to live here (s_forceAdvStoneNextMode /
// ...NextWeapon) are BotEngine members instead — duplicating those would have
// silently forked state between modules.
// ============================================================================

namespace {
	struct AdventurerStoneTempleRange {
		Position fromPos;
		Position toPos;
		uint32_t townId;
	};
	// Mirrors config.Temples in adventurers_stone.lua (data-otservbr-global), minus
	// Ankrahmun/Darashia: those temples' PZ rectangle z does not match CITY_WALK_Z, so
	// bots arriving at the regular Temple POI position would never satisfy the range
	// check. (Ankrahmun PZ z=8 vs walkZ=7; Darashia PZ z=1 tower vs walkZ=7.)
	// Update this list if the upstream action.xml file changes.
	constexpr AdventurerStoneTempleRange kAdventurerStoneTempleRanges[] = {
		{ Position(32727, 31632, 7),  Position(32736, 31639, 7),  5  },  // Ab'Dendriel
		{ Position(32358, 31777, 7),  Position(32364, 31787, 7),  6  },  // Carlin
		{ Position(32642, 31921, 11), Position(32656, 31929, 11), 7  },  // Kazordoon
		{ Position(32365, 32231, 7),  Position(32374, 32243, 7),  8  },  // Thais
		{ Position(32953, 32072, 7),  Position(32963, 32081, 7),  9  },  // Venore
		{ Position(33208, 31803, 8),  Position(33225, 31819, 8),  11 },  // Edron
		{ Position(33018, 31514, 11), Position(33032, 31531, 11), 12 },  // Farmine
		{ Position(32313, 32818, 7),  Position(32322, 32830, 7),  14 },  // Liberty Bay
		{ Position(32590, 32740, 7),  Position(32600, 32750, 7),  15 },  // Port Hope
		{ Position(32209, 31130, 7),  Position(32215, 31136, 7),  16 },  // Svargrond
		{ Position(32785, 31275, 7),  Position(32789, 31279, 7),  17 },  // Yalahar
		{ Position(33444, 31313, 9),  Position(33452, 31324, 9),  18 },  // Gray Beach
		{ Position(33586, 31895, 6),  Position(33602, 31902, 6),  20 },  // Rathleton
		{ Position(33510, 32360, 6),  Position(33516, 32365, 6),  21 },  // Roshamuul
		{ Position(33916, 31474, 5),  Position(33926, 31480, 5),  22 },  // Issavi
	};
	// Catches DB/code drift: if rows are added or removed without updating, build fails.
	static_assert(std::size(kAdventurerStoneTempleRanges) == 15,
		"kAdventurerStoneTempleRanges should contain 15 entries (17 from action.xml minus Ankrahmun/Darashia)");

	constexpr Position kAdventurerStoneDest = Position(32210, 32300, 6);
	constexpr Position kAdventurerStoneForcefield = Position(32210, 32292, 6);
	// BOT_LIVENESS_PACK Phase A.4: AdvStone island bbox check used by POI crowd-cap
	// + Phase-B density-cap exemptions lives at file scope ~line 2176 (function
	// `isOnAdvStoneIsland`). Don't duplicate it here.
	// Verified from data-otservbr-global/lib/core/storages.lua:1806
	// Storage.Quest.U9_80.AdventurersGuild.Stone = 52130
	constexpr int32_t STORAGE_ADVENTURERS_GUILD_STONE = 52130;

	// ---- Elemental shrine hubs (BOT_TELEPORT_TILE_SAFETY) ----
	// Exact mirror of the AdventurersGuild storage bridge above, for the four elemental
	// shrines. data-otservbr-global/scripts/movements/teleport/shrine_entrance.lua teleports a
	// player from one of 52 entrance tiles (13 towns x 4 elements) to that element's hub AND
	// sets Storage.ShrineEntrance to the town's INDEX; shrine_exit.lua then reads that index to
	// pick which town the hub's mystic flames send the player back to.
	//
	// Bots reach a hub two ways that both SKIP the entrance tile — a script `synth_bridge`
	// TELEPORT waypoint, and the Feyrist exit portal (feyrist_exit.lua aid 24999-25002, whose
	// four destinations ARE these hubs). With the storage unset, shrine_exit.lua falls through
	// to `player:getTown():getTemplePosition()`, which silently does nothing for a bot player —
	// verified live 2026-08-02: the bot stands on the flame indefinitely. This is the exact
	// failure the adv-stone bridge at bot_engine.cpp:812-824 already documents for aid:4253.
	//
	// Verified from data-otservbr-global/lib/core/storages.lua:116
	constexpr int32_t STORAGE_SHRINE_ENTRANCE = 30060;

	// shrine_entrance.lua destinations (ice / earth / fire / energy).
	constexpr Position kShrineHubs[] = {
		Position(32192, 31419, 2),   // ice
		Position(32972, 32227, 7),   // earth
		Position(32911, 32336, 15),  // fire
		Position(33059, 32716, 5),   // energy
	};

	// Canary town id for each index of shrine_exit.lua's `exitDestination` list, IN ORDER.
	// The storage value is an INDEX into that hardcoded 13-entry table, NOT a town id (this is
	// the one asymmetry with the adv-stone bridge, whose storage IS a town id). An out-of-range
	// value makes shrine_exit.lua evaluate Position(nil) and throw, so every write must be
	// clamped to 1..13 — see botShrineIndexForTown.
	constexpr uint32_t kShrineTownOrder[] = {
		6,  // 1  Carlin
		8,  // 2  Thais
		9,  // 3  Venore
		5,  // 4  Ab'Dendriel
		7,  // 5  Kazordoon
		13, // 6  Darashia
		10, // 7  Ankrahmun
		11, // 8  Edron
		14, // 9  Liberty Bay
		15, // 10 Port Hope
		16, // 11 Svargrond
		17, // 12 Yalahar
		20, // 13 Oramond
	};
	static_assert(std::size(kShrineTownOrder) == 13,
		"kShrineTownOrder must match shrine_exit.lua's 13-entry exitDestination list");

	// #282: Feyrist is reached through the elemental shrines, never by boat. Index-aligned with
	// kShrineTownOrder. The EARTH entrance of each town (shrine_entrance.lua `earth`: stepping on it
	// drops the player at the earth hub and stamps ShrineEntrance = index), and where the hub's exit
	// flames drop a player whose ShrineEntrance is that index (shrine_exit.lua `exitDestination`).
	// Earth only: its gem (small emerald) lands next to the Feyrist temple; ice/fire/energy land
	// 60-100 tiles out in the wilds (gems.lua), which no authored route walks.
	constexpr Position kShrineEarthEntrance[] = {
		Position(32364, 31780, 9),  Position(32360, 32239, 6),  Position(32958, 32079, 5),
		Position(32678, 31686, 2),  Position(32649, 31928, 11), Position(33232, 32389, 5),
		Position(33131, 32806, 4),  Position(33266, 31831, 9),  Position(32339, 32842, 8),
		Position(32625, 32740, 4),  Position(32215, 31130, 8),  Position(32787, 31243, 5),
		Position(33596, 31901, 4),
	};
	constexpr Position kShrineExitLanding[] = {
		Position(32360, 31781, 9),  Position(32369, 32242, 6),  Position(32958, 32077, 5),
		Position(32681, 31686, 2),  Position(32646, 31925, 11), Position(33230, 32392, 5),
		Position(33130, 32815, 4),  Position(33266, 31835, 9),  Position(32337, 32837, 8),
		Position(32628, 32743, 4),  Position(32213, 31132, 8),  Position(32786, 31245, 5),
		Position(33594, 31899, 4),
	};
	static_assert(std::size(kShrineEarthEntrance) == 13 && std::size(kShrineExitLanding) == 13,
		"shrine entrance/exit tables are index-aligned with kShrineTownOrder");
	constexpr uint32_t FEYRIST_TOWN_ID = 26;
	constexpr Position kEarthHubStand = Position(32973, 32227, 7);   // beside the earth shrine
	constexpr Position kEarthShrineUse = Position(32973, 32226, 7);  // gems.lua: aid 15003
	constexpr uint16_t EARTH_GEM_ITEM_ID = 3032;                     // small emerald
	constexpr Position kFeyristShrineLanding = Position(33539, 32209, 7); // gems.lua [3032].destination
	constexpr Position kFeyristExitShrine = Position(33539, 32208, 7);    // feyrist_exit.lua aid 24999 -> earth hub
	constexpr Position kEarthHubExitFlame = Position(32971, 32228, 7);    // shrine_exit.lua flame
	// bot_storages.csv: ThreatenedDreams.Mission01 = 16 (what gems.lua checks) is granted from this level.
	constexpr uint32_t FEYRIST_MIN_LEVEL = 60;
	// #291: Roshamuul is served from Thais only (Captain Bluebear <-> Captain Chelop). Two ways in and
	// out, picked by where the journey is going (bot_travel.cpp pickRoshamuulMode):
	//   mode 1 (temple, depot, shops, prison hunts): greet Bluebear, then a deliberate teleport to the
	//          Roshamuul temple; out by the temple's flying carpet (roshamuul_carpet.lua, aid 4256),
	//          which drops the passenger on the Thais temple.
	//   mode 2 (anywhere else): hi / roshamuul / yes, sail to Chelop's dock; out by Chelop to Thais.
	constexpr uint32_t THAIS_TOWN_ID = 8;
	constexpr uint32_t ROSHAMUUL_TOWN_ID = 21;
	constexpr Position kRoshamuulCarpet = Position(33514, 32345, 4); // aid 4256 step-in -> Thais temple

	// Dwell sub-activity landmarks on the Adv Stone island (z=7 dungeon section).
	// Both tiles are themselves non-walkable — bots stand on adjacent walkable tiles.
	constexpr Position kAdvStoneRewardChest = Position(32192, 32292, 7);
	constexpr Position kAdvStoneExerciseDummy = Position(32196, 32296, 7);

	// Lasting Exercise weapon item IDs (max-charge variant: 14400 charges each).
	// Bots get all 8 added to backpack on activation; one is picked at random per Mode 2 trip.
	constexpr uint16_t kLastingExerciseIds[] = {
		35285, // sword (melee)
		35286, // axe (melee)
		35287, // club (melee)
		44067, // shield (melee)
		50295, // wraps/fist (melee)
		35288, // bow (ranged, allowFarUse)
		35289, // rod (ranged, allowFarUse)
		35290, // wand (ranged, allowFarUse)
	};
	constexpr uint16_t kLastingExerciseCharges = 14400;

	// One of each in every bot's gear bag: avalanche, great fireball, sudden death, magic wall, paralyze.
	constexpr uint16_t kSeededRuneIds[] = { 3161, 3191, 3155, 3180, 3165 };

	/** The bag inside a bot's backpack that holds its runes or training weapons; none in an old backpack. */
	inline std::shared_ptr<Container> botGearBag(const std::shared_ptr<Container>& backpack) {
		for (const auto& item : backpack->getItemList()) {
			const auto& bag = item ? item->getContainer() : nullptr;
			if (bag && std::ranges::any_of(bag->getItemList(), [](const std::shared_ptr<Item>& i) {
					return i && (std::ranges::find(kSeededRuneIds, i->getID()) != std::end(kSeededRuneIds) || std::ranges::find(kLastingExerciseIds, i->getID()) != std::end(kLastingExerciseIds));
				})) {
				return bag;
			}
		}
		return nullptr;
	}

	inline bool isMeleeExerciseWeapon(uint16_t id) {
		return id == 35285 || id == 35286 || id == 35287 || id == 44067 || id == 50295;
	}

	// Minimum Chebyshev distance from the dummy when a ranged weapon is picked for
	// mode-2 training. Without this bias, trySetDummy's collectFreeWithLOS scan
	// returns ALL valid LOS tiles in the 11x11 radius-5 grid and selectAdvStoneSubActivity
	// picks uniformly — adjacent (distance 1) tiles are equally likely as far ones.
	// allowFarUse=true means the weapon mechanically works at any distance, but a bot
	// holding a bow standing next to a dummy looks cosmetically wrong. Setting min=3
	// excludes the 5x5 block centred on the dummy, leaving ~16 candidates for typical
	// dungeon geometry. Fall-back-to-all-candidates path in trySetDummy preserves trip
	// completion if a cramped layout has no distance-3+ free tiles.
	constexpr int32_t kRangedDummyMinDist = 3;

	// Fast-test mode: clamps ALL Adv Stone dwells to 30s so a debug,1 run cycles through
	// all 3 modes quickly. Toggle to true for fast iteration; production uses false:
	//   mode 0/1 -> 60-300s, mode 2 (dummy training) -> 180-1800s (3-30 min).
	constexpr bool kAdvStoneFastTestMode = false;

	// Force-mode override for the NEXT Adv Stone trip (one-shot). Set via the
	// `advstone <chest|dummy|waypoint>` bot command to deterministically test each
	// sub-activity instead of waiting for a random roll. Reset to 0 after consumption.
	// 0 = random (production behavior), 1 = chest, 2 = dummy, 3 = waypoint
	uint8_t s_forceAdvStoneNextMode = 0;
	// Force-weapon override for the NEXT dummy trip (one-shot). Set via
	// `advstone dummy <itemId>` to deterministically pick e.g. a ranged weapon.
	// 0 = random pick from kLastingExerciseIds.
	uint16_t s_forceAdvStoneNextWeapon = 0;

	inline int32_t advStoneDwellSecs(uint8_t mode) {
		if (kAdvStoneFastTestMode) return 30;
		// Config-driven per BOT_LIVENESS_PACK Phase A.5. mode==1 (chest) was previously
		// sharing mode==0's [60,300] range — extended to give visible reward-chest dwell.
		if (mode == 2) {
			return uniform_random(g_configManager().getNumber(BOT_ADV_STONE_DWELL_DUMMY_MIN_SEC),
			                      g_configManager().getNumber(BOT_ADV_STONE_DWELL_DUMMY_MAX_SEC));
		}
		if (mode == 1) {
			return uniform_random(g_configManager().getNumber(BOT_ADV_STONE_DWELL_CHEST_MIN_SEC),
			                      g_configManager().getNumber(BOT_ADV_STONE_DWELL_CHEST_MAX_SEC));
		}
		return uniform_random(g_configManager().getNumber(BOT_ADV_STONE_DWELL_IDLE_MIN_SEC),
		                      g_configManager().getNumber(BOT_ADV_STONE_DWELL_IDLE_MAX_SEC));
	}

	uint32_t findAdventurerStoneTownAt(const Position& pos) {
		for (const auto& r : kAdventurerStoneTempleRanges) {
			if (pos.x >= r.fromPos.x && pos.x <= r.toPos.x
					&& pos.y >= r.fromPos.y && pos.y <= r.toPos.y
					&& pos.z == r.fromPos.z) {
				return r.townId;
			}
		}
		return 0;
	}
} // anonymous namespace

namespace {
	// Phase 6: index-based progression. Every VIRTUAL_MS_PER_WAYPOINT, advance
	// bot's waypoint index by 1 and snap currentPos to that waypoint. No distance
	// math, no path simulation — bots virtually progress at a uniform 1 wp / 5s.
	// Wake places the bot at exactly that waypoint (always reachable since the
	// script author put it there).
	constexpr int64_t VIRTUAL_MS_PER_WAYPOINT = 5000;
	// #284: every hibernated bot's virtual position reaches the DB at most this long after it changed.
	constexpr int64_t POSITION_FLUSH_PERIOD_MS = 60000;
	// Shutdown: how long saveAllStates waits for the last flush to commit (it is milliseconds).
	constexpr int POSITION_FLUSH_SHUTDOWN_WAIT_MS = 5000;
}

namespace {
	bool isFreeWalkableTile(const Position& p) {
		auto tile = g_game().map.getTile(p);
		if (!tile) return false;
		if (tile->hasFlag(TILESTATE_BLOCKSOLID)) return false;
		if (auto creatures = tile->getCreatures(); creatures && !creatures->empty()) return false;
		return true;
	}

	std::vector<Position> collectAdjacentFree(const Position& center) {
		std::vector<Position> out;
		static const std::pair<int, int> offsets[] = {
			{-1, -1}, {0, -1}, {1, -1},
			{-1,  0},          {1,  0},
			{-1,  1}, {0,  1}, {1,  1},
		};
		for (const auto& [dx, dy] : offsets) {
			Position p(static_cast<uint16_t>(static_cast<int32_t>(center.x) + dx),
			           static_cast<uint16_t>(static_cast<int32_t>(center.y) + dy),
			           center.z);
			if (isFreeWalkableTile(p)) out.push_back(p);
		}
		return out;
	}

	// Radius-N scan around center on same z. Pruned by isSightClear so ranged shots can land.
	std::vector<Position> collectFreeWithLOS(const Position& center, int radius) {
		std::vector<Position> out;
		for (int dy = -radius; dy <= radius; ++dy) {
			for (int dx = -radius; dx <= radius; ++dx) {
				if (dx == 0 && dy == 0) continue;
				Position p(static_cast<uint16_t>(static_cast<int32_t>(center.x) + dx),
				           static_cast<uint16_t>(static_cast<int32_t>(center.y) + dy),
				           center.z);
				if (!isFreeWalkableTile(p)) continue;
				if (!g_game().map.isSightClear(p, center, true)) continue;
				out.push_back(p);
			}
		}
		return out;
	}
}

namespace {

constexpr const char* DBG_TAG = "[BOT:DBG]";
constexpr const char* EVT_TAG = "[BOT:EVT]";

// dirShort() and aoeAreaTypeName() are defined as static functions at the top
// of this file (forward-needed by castSpell and other mid-file call sites).

// Pick a one-char grid symbol for a creature. Lowercase = monster (first letter of name),
// 'N' = NPC, 'P' = player. Returns 0 for "no creature on tile".
char gridSymbolForCreature(const std::shared_ptr<Creature>& c) {
	if (!c) return 0;
	if (c->getPlayer()) return 'P';
	if (c->getNpc()) return 'N';
	if (c->getMonster()) {
		const auto& name = c->getName();
		if (!name.empty()) {
			char ch = name[0];
			if (ch >= 'A' && ch <= 'Z') ch = char(ch + 32); // tolower
			return ch;
		}
		return 'm';
	}
	return 0;
}

// Tile symbol resolution: returns one char for the grid cell at (x,y,z) relative to bot.
// '?' = unloaded, '@' = bot, creature symbols, then '*' = floor change, 'F' = damage field,
// '#' = blocked, '.' = walkable. The caller plots '@' for the bot's own tile.
char gridSymbolForTile(const Position& pos, Tile* tile) {
	if (!tile) return '?';
	// Creatures first (most informative)
	if (auto creatures = tile->getCreatures(); creatures && !creatures->empty()) {
		// Priority: player > npc > monster
		std::shared_ptr<Creature> pick;
		for (const auto& c : *creatures) {
			if (!c) continue;
			if (c->getPlayer()) { pick = c; break; }
			if (c->getNpc()) { pick = c; }
			else if (!pick && c->getMonster()) { pick = c; }
		}
		if (auto sym = gridSymbolForCreature(pick); sym != 0) return sym;
	}
	if (tile->hasFlag(TILESTATE_FLOORCHANGE) || tile->hasFlag(TILESTATE_TELEPORT)) return '*';
	if (tile->hasFlag(TILESTATE_MAGICFIELD)) return 'F';
	if (tile->hasFlag(TILESTATE_BLOCKSOLID) || tile->hasFlag(TILESTATE_BLOCKPATH)) return '#';
	return '.';
}

} // namespace

// BOT_NAV_REALISM Phase 8 increment 3: every bot teleport is a moment the bot does something a
// real player cannot, so each is counted by its enclosing function (__func__ — a manual tag could
// drift out of date). The counter itself is a BotEngine member (teleportSites_), NOT a file-scope
// static: as a static in this shared header each engine TU would tally into its own map and the
// 5-min summary would silently under-report every module except the one that prints it. The macro
// resolves botCountTeleport() against `this`, so it is usable only inside BotEngine members —
// which is exactly where every teleport call site lives.
// #391: the macro goes through botEngineTeleport, which also drops the bot's walk in flight (queued
// steps, the walk event, a pending walk-pause replay). A server teleport stops the walk event but
// keeps listWalkDir, and every engine site writes bot.currentPos itself, which hides the jump from
// processBot's teleport detection -- the one place that used to clear the queue. A dead queue then
// froze the bot where it landed (`stop` -> temple: the next journey stood 5 min until its timeout).
#define BOT_TELEPORT(...) botEngineTeleport(__func__, __VA_ARGS__)
// #104: a RESCUE teleport (the bot is lost, stuck or behind, and the engine jumps it). Same call
// shape as BOT_TELEPORT plus the BotState, but routed through rescueTeleport(), which hides the jump
// from any real player or cast viewer. Non-rescue jumps (admin commands, wake placement, boats, the
// Adventurer's Stone, reload) stay on BOT_TELEPORT.
#define BOT_RESCUE_TELEPORT(bot, player, dest, push) rescueTeleport((bot), (player), (dest), (push), __func__)

// ---- Hunt/nav helpers shared across engine modules (Phase 11) ----
// Stateless: constants and pure functions, so the per-TU copy is harmless.
static constexpr uint16_t MACHETE_ITEM_ID = 3308;

// ---- Floor-change mechanism item ids (TRUE MULTI-FLOOR: hoisted from
// bot_engine.cpp file scope so the portal-graph builder in bot_zgraph.cpp uses
// the exact same id sets as the runtime FC state machine). Stateless consts —
// per-TU copies are harmless.
static constexpr uint16_t SEWER_ITEM_ID = 435; // standard sewer grate (USE to go down)
static constexpr uint16_t SHOVEL_ITEM_ID = 3457; // shared: bot_nav.cpp builds USE_WITH z-leg waypoints
// Shovel hole ground IDs (from register_actions.lua)
static const std::vector<uint16_t> SHOVEL_HOLE_IDS = { 593, 606, 608, 867, 21341 };
// #288: what a machete cuts (register_actions.lua onUseMachete: jungleGrass, wildGrowth, reed).
static const std::vector<uint16_t> MACHETE_TARGET_IDS = { 3696, 3702, 17153, 2130, 3635, 30224, 30623 };
// #288: the Ankrahmun dig sand. onUseShovel on ground 231 carrying actionid 100 opens hole 615
// one dig in five; a player keeps digging until it opens, then walks onto it.
static constexpr uint16_t DIG_SAND_GROUND_ID = 231;
static constexpr uint16_t DIG_SAND_ACTION_ID = 100;

// #288: the item on `tile` a player's use-with crosshair lands on when aimed at one of `ids`,
// plus its stack index -- what the client sends as stackpos. Stacked items first (a stone pile
// lying on sand, jungle grass over the jungle floor), then the ground. nullptr if none.
// A creature on the tile still wins STACKPOS_USETARGET server-side, exactly as for a player.
static inline std::shared_ptr<Item> botFindTileItem(const std::shared_ptr<Tile>& tile,
                                                    const std::vector<uint16_t>& ids, int32_t& stackIdx) {
	stackIdx = -1;
	if (!tile) return nullptr;
	if (const auto* items = tile->getItemList()) {
		for (const auto& item : *items) {
			if (std::find(ids.begin(), ids.end(), item->getID()) != ids.end()) {
				stackIdx = tile->getThingIndex(item);
				return item;
			}
		}
	}
	if (const auto& ground = tile->getGround(); ground && std::find(ids.begin(), ids.end(), ground->getID()) != ids.end()) {
		stackIdx = tile->getThingIndex(ground);
		return ground;
	}
	return nullptr;
}
// #443: what a shovel acts on at `tile`, as onUseShovel decides it: a SHOVEL_HOLE_IDS pile anywhere,
// or the stone pile 1822 on one of the script's own tiles (botnav::kShovelScriptedPiles, which
// teleports the user). A 1822 anywhere else is decoration the shovel ignores, so it is no match.
// The one test every shovel site uses: castToolAt's aim, the FC machine, `hole` rows.
static const std::vector<uint16_t> SHOVEL_SCRIPTED_PILE_IDS = { botnav::SHOVEL_SCRIPTED_PILE_ID };
static inline std::shared_ptr<Item> botFindShovelPile(const std::shared_ptr<Tile>& tile, int32_t& stackIdx) {
	if (auto pile = botFindTileItem(tile, SHOVEL_HOLE_IDS, stackIdx)) {
		return pile;
	}
	if (tile) {
		const Position& p = tile->getPosition();
		if (botnav::shovelScriptedPileAt(p.x, p.y, p.z)) {
			return botFindTileItem(tile, SHOVEL_SCRIPTED_PILE_IDS, stackIdx);
		}
	}
	return nullptr;
}
// Rope spot ground IDs (from register_actions.lua)
static const std::vector<uint16_t> ROPE_SPOT_IDS = { 386, 421, 12935, 12936, 14238, 17238, 21501, 21965, 21966, 21967, 21968, 23363 };
// Common ladder IDs that have floorchange="down" but NOT type="ladder" in items.xml.
// These are USE items for going UP (the server action handles the teleport).
static const std::unordered_set<uint16_t> LADDER_ITEM_IDS = { 433, 482, 483, 1948, 1968, 5542, 9116, 12799, 17230, 20474, 20475 };
static inline bool isLadderItemId(uint16_t id) {
	return LADDER_ITEM_IDS.count(id) > 0;
}

// TRUE MULTI-FLOOR: the hop the FC state machine is currently executing on
// behalf of the z-route planner. Engine-side state (NOT in BotState — no ABI
// change): keyed by guid in BotEngine::s_plannedFc.
struct ZPlannedHop {
	botnav::ZPortal portal {};
	int64_t plannedAt = 0;
};
static uint32_t botNavSeed(uint32_t guid) {
	static const int64_t s_navSeedEpoch = OTSYS_TIME();
	uint64_t mixed = (static_cast<uint64_t>(guid) * 0x9E3779B97F4A7C15ULL)
		^ static_cast<uint64_t>(s_navSeedEpoch);
	mixed ^= mixed >> 32;
	return static_cast<uint32_t>(mixed);
}
static inline uint64_t botTileKey(const Position& p) {
	return (static_cast<uint64_t>(p.x) << 24) | (static_cast<uint64_t>(p.y) << 8) | static_cast<uint64_t>(p.z);
}
static bool isWalkOnFcTile(const Position& pos) {
	auto tile = g_game().map.getTile(pos);
	return tile && (tile->hasFlag(TILESTATE_FLOORCHANGE) || tile->hasFlag(TILESTATE_TELEPORT));
}
// True when `p` is on/near one of the four elemental shrine hubs. Radius, not equality: the
// hunt scripts' landings sit a few tiles off the exact hub tile (e.g. script 17/18 end at
// (33063,32716,5), 4 tiles from the energy hub), and the Feyrist exit portal drops the bot
// one tile diagonal from the earth hub.
inline bool botNearShrineHub(const Position& p, int32_t radius = 12) {
	for (const auto& hub : kShrineHubs) {
		if (p.z != hub.z) continue;
		const int32_t d = std::max(std::abs(static_cast<int32_t>(p.x) - static_cast<int32_t>(hub.x)),
		                           std::abs(static_cast<int32_t>(p.y) - static_cast<int32_t>(hub.y)));
		if (d <= radius) return true;
	}
	return false;
}

// Map a canary town id to shrine_exit.lua's 1-based exitDestination index. ALWAYS returns a
// value in 1..13 — an out-of-range storage value would make shrine_exit.lua evaluate
// Position(nil) and throw, so the "no shrine entrance in this town" case (Dawnport, Farmine,
// Krailos, Roshamuul, Issavi, Feyrist) falls back to the geographically nearest shrine town
// rather than to something unrepresentable. Per the user, routes shouldn't reach a hub from
// those towns at all, so the fallback firing is itself a signal — hence the warn log.
inline uint8_t botShrineIndexForTown(uint32_t townId) {
	for (size_t i = 0; i < std::size(kShrineTownOrder); ++i) {
		if (kShrineTownOrder[i] == townId) return static_cast<uint8_t>(i + 1);
	}
	// Unmapped: nearest shrine town by temple position.
	uint8_t best = 2; // Thais — safe, central default if even the temple lookup fails
	auto srcTown = g_game().map.towns.getTown(townId);
	if (srcTown) {
		const Position src = srcTown->getTemplePosition();
		int32_t bestDist = INT32_MAX;
		for (size_t i = 0; i < std::size(kShrineTownOrder); ++i) {
			auto t = g_game().map.towns.getTown(kShrineTownOrder[i]);
			if (!t) continue;
			const Position tp = t->getTemplePosition();
			const int32_t d = std::max(std::abs(static_cast<int32_t>(src.x) - static_cast<int32_t>(tp.x)),
			                           std::abs(static_cast<int32_t>(src.y) - static_cast<int32_t>(tp.y)));
			if (d < bestDist) { bestDist = d; best = static_cast<uint8_t>(i + 1); }
		}
	}
	botlog::warn("[SHRINE] town {} has no shrine entrance — falling back to exitDestination index {}",
		townId, best);
	return best;
}

// Stamp Storage.ShrineEntrance so the hub's mystic flames send this bot back to a real town.
// Exact mirror of the adv-stone bridge (bot_engine.cpp:812-824): the bot never physically
// walked an entrance tile, so we supply the state the MoveEvent expects. The value is derived
// from the bot's DB HOME town — that is the same intent as shrine_exit.lua's own fallback
// (`player:getTown():getTemplePosition()`), just expressed as an index so it lands on a
// hardcoded-valid mainland position instead of a temple position that is invalid for some
// bot towns. Idempotent: re-stamping the same value is skipped so this can sit on a hot path.
inline void botStampShrineIndex(const std::shared_ptr<Player>& player, uint8_t idx, const char* site) {
	if (!player || idx < 1 || idx > std::size(kShrineTownOrder)) return;
	if (player->getStorageValue(STORAGE_SHRINE_ENTRANCE) == static_cast<int32_t>(idx)) return;
	player->addStorageValue(STORAGE_SHRINE_ENTRANCE, static_cast<int32_t>(idx));
	botlog::debug("[SHRINE] {} — stamped ShrineEntrance={} (town {}) via {}",
		player->getName(), idx, kShrineTownOrder[idx - 1], site);
}

inline void botStampShrineReturn(const std::shared_ptr<Player>& player, const char* site) {
	if (!player) return;
	const auto& town = player->getTown();
	botStampShrineIndex(player, botShrineIndexForTown(town ? town->getID() : 0), site);
}

// Route-declared return town: `shrine_return:<idx>` in a waypoint's extra_data.
//
// The town CANNOT be derived from the route's own town_id — verified live: both
// bot_city_routes.town_id and bot_hunt_scripts.town_id are 26 (Feyrist) for every route that
// walks a bot onto a hub flame. That is the OWNING town, not the destination, and Feyrist has
// no shrine entrance at all. Nor can it come from the bot: the same hub serves bots from every
// town, and which town a given ROUTE returns to is a property of how that route was authored
// (the Feyrist hunt scripts go out via Port Hope; the Feyrist city routes walk back through
// Thais). So the route declares it, the same way tile_item:/fish:/tool: markers work.
inline bool botStampShrineReturnMarker(const std::shared_ptr<Player>& player,
                                       const std::string& extraData, const char* site) {
	static const std::string kPrefix = "shrine_return:";
	if (extraData.rfind(kPrefix, 0) != 0) return false;
	int parsed = 0;
	try {
		parsed = std::stoi(extraData.substr(kPrefix.size()));
	} catch (...) {
		botlog::warn("[SHRINE] malformed marker '{}' — ignoring", extraData);
		return false;
	}
	if (parsed < 1 || parsed > static_cast<int>(std::size(kShrineTownOrder))) {
		botlog::warn("[SHRINE] marker '{}' out of range 1..{} — ignoring",
			extraData, std::size(kShrineTownOrder));
		return false;
	}
	botStampShrineIndex(player, static_cast<uint8_t>(parsed), site);
	return true;
}

// #413 / #401 round 8: the facing a levitate row asks for. Accepts "face_<dir>", "levitate_<dir>_<up|down>",
// "levitate_<dir>" and the one-letter forms (n/s/e/w); nullopt = the text names no direction.
inline std::optional<Direction> botLevitateDirFromExtra(std::string_view extra) {
	auto word = [](std::string_view w) -> std::optional<Direction> {
		if (w == "north" || w == "n") return DIRECTION_NORTH;
		if (w == "south" || w == "s") return DIRECTION_SOUTH;
		if (w == "east" || w == "e") return DIRECTION_EAST;
		if (w == "west" || w == "w") return DIRECTION_WEST;
		return std::nullopt;
	};
	size_t start = 0;
	while (start <= extra.size()) {
		const size_t us = extra.find('_', start);
		const std::string_view tok = extra.substr(start, us == std::string_view::npos ? std::string_view::npos : us - start);
		if (tok != "face" && tok != "levitate") {
			if (const auto d = word(tok)) {
				return d;
			}
		}
		if (us == std::string_view::npos) {
			break;
		}
		start = us + 1;
	}
	return std::nullopt;
}
// #68/#85 levitate chains: a route that levitates two floors in a row (Formorgar 1234, the Eleonore quest 1286, the
// Black Knight / Secret Service quests 1284/1285, the Sea Serpent dive 62) reaches its second levitate row 1-2 s after
// the first cast, inside the spell's own 2 s cooldown (levitate.lua: cooldown and support-group cooldown 2000): the
// cast said "You are exhausted" (result=2) and the row fell back to the FC machine. A player waits out the cooldown,
// so the row holds until both run out (bounded by LEVITATE_HOLD_MAX_MS; [LEVITATE] ... held=<ms>).
inline constexpr uint16_t LEVITATE_SPELL_ID = 81;
inline constexpr int64_t LEVITATE_HOLD_MAX_MS = 4000;
inline std::unordered_map<uint32_t, int64_t> s_levitateHoldSince; // guid -> when the row started waiting
inline uint64_t s_levitateHolds = 0; // casts that waited out a cooldown
inline bool botLevitateCoolingDown(const std::shared_ptr<Player>& p) {
	return p && (p->hasCondition(CONDITION_SPELLCOOLDOWN, LEVITATE_SPELL_ID) || p->hasCondition(CONDITION_SPELLGROUPCOOLDOWN, SPELLGROUP_SUPPORT));
}
// True = the levitate row at hand should wait this tick (the cooldown runs and the hold is not past its cap).
inline bool botLevitateHold(uint32_t guid, const std::shared_ptr<Player>& p, int64_t now) {
	if (!botLevitateCoolingDown(p)) {
		return false;
	}
	auto [it, fresh] = s_levitateHoldSince.try_emplace(guid, now);
	if (!fresh && now - it->second > LEVITATE_HOLD_MAX_MS + 10000) {
		it->second = now; // a hold left over from a row the bot never cast (it left the route): start again
		return true;
	}
	return fresh || now - it->second < LEVITATE_HOLD_MAX_MS;
}
// The direction levitate.lua would succeed in from `at` (its own tile tests): up = nothing solid above
// the caster and ground, not solid, not a floor change on z-1 in front; down = nothing in front on this
// floor and such ground on z+1 in front. nullopt = no side works from here.
inline std::optional<Direction> botLevitateProbeDir(const Position& at, bool up) {
	if ((up && at.z == 8) || (!up && at.z == 7) || (up && at.z == 0) || (!up && at.z >= 15)) {
		return std::nullopt; // levitate.lua refuses these floors
	}
	static constexpr Direction kDirs[4] = { DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST };
	static constexpr int32_t kDx[4] = { 0, 1, 0, -1 };
	static constexpr int32_t kDy[4] = { -1, 0, 1, 0 };
	auto open = [](const std::shared_ptr<Tile>& t, uint32_t solidFlag) {
		return !t || (!t->getGround() && !t->hasFlag(solidFlag));
	};
	if (up && !open(g_game().map.getTile(Position(at.x, at.y, static_cast<uint8_t>(at.z - 1))), TILESTATE_IMMOVABLEBLOCKSOLID)) {
		return std::nullopt;
	}
	for (int i = 0; i < 4; ++i) {
		const uint16_t x = static_cast<uint16_t>(static_cast<int32_t>(at.x) + kDx[i]);
		const uint16_t y = static_cast<uint16_t>(static_cast<int32_t>(at.y) + kDy[i]);
		if (!up && !open(g_game().map.getTile(Position(x, y, at.z)), TILESTATE_BLOCKSOLID)) {
			continue;
		}
		const auto dest = g_game().map.getTile(Position(x, y, static_cast<uint8_t>(up ? at.z - 1 : at.z + 1)));
		if (dest && dest->getGround() && !dest->hasFlag(TILESTATE_IMMOVABLEBLOCKSOLID) && !dest->hasFlag(TILESTATE_FLOORCHANGE)) {
			return kDirs[i];
		}
	}
	return std::nullopt;
}

// #401 round 8: what a player says to an NPC AFTER the greeting goes through the NPC channel. The
// stock npc_handler.lua onSay (line ~464) processes a message only when the player is NOT in
// interaction with the NPC, or when it is in interaction AND the message is TALKTYPE_PRIVATE_PN: once
// "hi" has opened the interaction, a plain TALKTYPE_SAY ("cormaya", "yes") is dropped. The client sends
// those words through the NPC channel, which the server routes to Game::playerSpeakToNpc
// (TALKTYPE_PRIVATE_PN to every NPC in view; botSayToNpc does the same).
// Bots said them with internalCreatureSay(TALKTYPE_SAY),
// so 646 of 646 town-travel talks and every hunt ride had npcMoved=0 and fell back to the board.
// "hi" stays a local say (it opens the interaction, and nearby players see it).
// The body is Game::playerSpeakToNpc's (private there): every NPC in view gets the line as
// TALKTYPE_PRIVATE_PN. The UI-exhaust gate is left out (the dialog's pauses are seconds long), and so is
// the hireling filter (a hireling is never a travel NPC).
// #420: the NPC a bot last spoke to on the NPC channel while that NPC held its focus, and when (guid ->).
// hibernateBot's NPC-talk defer reads it once no NPC in talk range is interacting with the bot: after an
// NPC ride's board fallback the bot stands at the far dock, the captain's reply (npclib SayEvent, 1 s,
// plus its message table) is still queued, and a hibernate in that window logged `NpcHandler:say ...
// Player parameter missing` (round 9: 3 errors; 7 of 21 defers ended with no released/expired line).
// #433: focusDropped = the NPC was holding the dialogue before this line and dropped it while handling
// it: "bye" (NpcHandler:unGreet says the farewell, THEN removeInteraction) or a passage (StdModule.travel:
// removeInteraction, say "Set the sails!", teleport). The SayEvent is queued all the same; hibernateBot
// holds such a bot for the SayEvent delay only (via=queued), not the 5 s away window.
struct BotNpcDialog {
	uint32_t npcId = 0;
	int64_t lastSayMs = 0;
	bool focusDropped = false;
};
inline std::unordered_map<uint32_t, BotNpcDialog> s_botNpcDialog;
inline void botSayToNpc(const std::shared_ptr<Player>& player, const std::string& text) {
	if (!player) {
		return;
	}
	const int64_t nowMs = OTSYS_TIME();
	s_botLastSayMs[player->getGUID()] = nowMs; // #410: an NPC-channel line counts as the bot's last say (hibernate defer)
	for (const auto& spectator : Spectators().find<Creature>(player->getPosition()).filter<Npc>()) {
		if (const auto npc = spectator->getNpc()) {
			const bool wasInteracting = npc->isInteractingWithPlayer(player->getID()); // #433
			npc->onCreatureSay(player, TALKTYPE_PRIVATE_PN, text);
			// #420: remember which NPC holds this dialogue, so the hibernate defer still sees it after the
			// bot has left the NPC's view (the board fallback teleports it to the far dock in the same tick).
			// #433: also when this very line ended it (see BotNpcDialog::focusDropped).
			const bool interacting = npc->isInteractingWithPlayer(player->getID());
			if (interacting || wasInteracting) {
				s_botNpcDialog[player->getGUID()] = { npc->getID(), nowMs, !interacting };
			}
		}
	}
}

// #401: an NPC ride inside a hunt leg (boat, steamship, carpet). Authored as waypoint_type `npc_travel`
// with extra_data `npc=<name>;say=<destination keyword>;to=<x>:<y>:<z>` (no commas: CSV). The loader
// stores it as NPC_INTERACT with extraData "npc_travel:" + that text, so the ABI enum is unchanged and
// every rule that already treats an NPC row as an action (approach grace, lookahead barrier, resume
// never past it, level-gate mechanism, splice anchor) holds for a ride too. The row's position is the
// tile beside the NPC the bot talks from; `to` is where the passage lands (the board fallback's target).
inline constexpr std::string_view NPC_TRAVEL_PREFIX = "npc_travel:";
struct NpcTravelSpec {
	std::string npc; // NPC name, compared case-insensitively
	std::string say; // the destination keyword said after "hi"
	Position to;     // landing
};
inline bool botIsNpcTravel(const Waypoint& w) {
	return w.type == WaypointType::NPC_INTERACT && w.extraData.starts_with(NPC_TRAVEL_PREFIX);
}
// Parses `npc=..;say=..;to=x:y:z`, with or without the "npc_travel:" prefix. False = malformed (any of
// the three missing, or `to` not three numbers in range).
inline bool botParseNpcTravel(std::string_view s, NpcTravelSpec& out) {
	if (s.starts_with(NPC_TRAVEL_PREFIX)) {
		s.remove_prefix(NPC_TRAVEL_PREFIX.size());
	}
	out = NpcTravelSpec {};
	auto trim = [](std::string_view v) {
		while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.remove_prefix(1);
		while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.remove_suffix(1);
		return v;
	};
	bool haveTo = false;
	while (!s.empty()) {
		const size_t semi = s.find(';');
		const std::string_view part = trim(s.substr(0, semi));
		s = semi == std::string_view::npos ? std::string_view {} : s.substr(semi + 1);
		const size_t eq = part.find('=');
		if (eq == std::string_view::npos) {
			continue;
		}
		const std::string_view key = trim(part.substr(0, eq));
		const std::string_view val = trim(part.substr(eq + 1));
		if (key == "npc") {
			out.npc = std::string(val);
		} else if (key == "say") {
			out.say = std::string(val);
		} else if (key == "to") {
			int32_t c[3] = { -1, -1, -1 };
			size_t k = 0;
			std::string_view rest = val;
			while (k < 3 && !rest.empty()) {
				const size_t colon = rest.find(':');
				const std::string_view num = rest.substr(0, colon);
				int32_t v = 0;
				const auto [p, ec] = std::from_chars(num.data(), num.data() + num.size(), v);
				if (ec != std::errc() || p != num.data() + num.size()) {
					return false;
				}
				c[k++] = v;
				rest = colon == std::string_view::npos ? std::string_view {} : rest.substr(colon + 1);
			}
			if (k != 3 || !rest.empty() || c[0] <= 0 || c[0] > 65535 || c[1] <= 0 || c[1] > 65535 || c[2] < 0 || c[2] > 15) {
				return false;
			}
			out.to = Position(static_cast<uint16_t>(c[0]), static_cast<uint16_t>(c[1]), static_cast<uint8_t>(c[2]));
			haveTo = true;
		}
	}
	return !out.npc.empty() && !out.say.empty() && haveTo;
}

static WaypointType parseWaypointType(const std::string& s) {
	if (s == "node") return WaypointType::NODE;
	if (s == "stand") return WaypointType::STAND;
	if (s == "ladder") return WaypointType::LADDER;
	if (s == "rope") return WaypointType::ROPE;
	if (s == "hole") return WaypointType::HOLE;
	if (s == "shovel") return WaypointType::HOLE;  // "shovel" and "hole" both mean dig-down
	if (s == "stairs_up") return WaypointType::STAIRS_UP;
	if (s == "stairs_down") return WaypointType::STAIRS_DOWN;
	if (s == "door") return WaypointType::DOOR;
	if (s == "action") return WaypointType::ACTION;
	if (s == "levitate_up") return WaypointType::LEVITATE_UP;
	if (s == "levitate_down") return WaypointType::LEVITATE_DOWN;
	if (s == "machete") return WaypointType::MACHETE;
	if (s == "use_with") return WaypointType::USE_WITH;
	if (s == "npc_interact") return WaypointType::NPC_INTERACT;
	if (s == "teleport") return WaypointType::TELEPORT;
	return WaypointType::NODE;
}

// ============================================================================
// BOT_CSV — authored-data CSV infrastructure (definitions in bot_csv.cpp).
//
// Lenient-LEXICAL / strict-SEMANTIC split: byte-level noise (BOM, CRLF/LF/lone-CR/mixed,
// blank lines, '#' comments, whitespace around unquoted fields, header order/case, '+' on
// ints) is normalized silently; anything that changes MEANING (unknown/missing/duplicate
// header column, wrong field count, bad integer, unknown enum, unterminated quote,
// duplicate key, orphan/missing file, phase order) throws BotCsvError and the WHOLE load
// aborts. There is no skip-row-and-continue mode.
//
// See implementation_plans/BOT_CSV_WAYPOINTS_IMPLEMENTATION_GUIDE.md §2.
// ============================================================================

inline constexpr const char* BOT_AUTHORED_DIR = "data/bot/authored";

struct BotCsvError {
	std::string file;
	size_t line = 0;   // 1-based physical line; 0 = whole-file problem
	size_t col = 0;    // 1-based field number; 0 = whole-line problem
	std::string reason;
	std::string format() const; // "file:line:col: reason" (omitting zero parts)
};

class BotCsvTable {
public:
	// Parses the whole file up front; throws BotCsvError on ANY lexical or header
	// violation. requiredCols/optionalCols are lowercase; a header column outside both
	// sets is fatal unless it starts with '_' (declared annotation column).
	static BotCsvTable load(const std::string& path,
	                        const std::vector<std::string>& requiredCols,
	                        const std::vector<std::string>& optionalCols);

	size_t rowCount() const {
		return rows_.size();
	}
	bool hasColumn(const std::string& col) const {
		return colIndex_.count(col) != 0;
	}
	// Field text: quoted fields verbatim, unquoted fields trimmed. Returns "" for an
	// optional column absent from this file.
	const std::string& raw(size_t row, const std::string& col) const;
	// Strict integer: trimmed, optional leading '+'/'-', digits only, range-checked.
	int64_t getInt(size_t row, const std::string& col, int64_t minVal, int64_t maxVal) const;
	// As getInt, but an empty/absent value yields def (for optional columns).
	int64_t getIntOr(size_t row, const std::string& col, int64_t minVal, int64_t maxVal, int64_t def) const;
	size_t sourceLine(size_t row) const {
		return rows_[row].sourceLine;
	}
	const std::string& fileName() const {
		return file_;
	}
	// Uniform semantic-error exit for loaders: throws BotCsvError at this row.
	[[noreturn]] void fail(size_t row, const std::string& col, const std::string& reason) const;

	// Public so callers can declare-then-assign (`BotCsvTable t; ... t = load(...)`)
	// around a try block. A default-constructed table is EMPTY, not invalid: rowCount()
	// is 0 and every accessor is index-driven off it, so nothing can read past the end.
	// load() remains the only thing that ever validates, which is the real invariant.
	BotCsvTable() = default;

private:
	struct Row {
		std::vector<std::string> fields;
		size_t sourceLine = 0;
	};
	std::string file_;
	std::unordered_map<std::string, size_t> colIndex_; // lowercased header name -> field slot
	std::vector<Row> rows_;
	inline static const std::string kEmpty {};
};

// Helpers shared by reader, writer and loaders (defined in bot_csv.cpp).
std::string botCsvTrim(const std::string& s);
std::string botCsvLower(std::string s);
// Writer: minimal quoting — quote iff the field contains , " CR LF, has leading/trailing
// whitespace (keeps unquoted-field trimming lossless), or starts with '#'.
std::string botCsvField(const std::string& s);
std::string botCsvFormatTs(int64_t msEpoch); // "YYYY-mm-dd HH:MM:SS" or "never"
// tmp + fsync(file) + one gitignored .bak + rename + fsync(dir). Never in-place.
bool botCsvAtomicWrite(const std::string& path, const std::string& content, std::string& errOut);
// STRICT enum: exactly the strings parseWaypointType recognizes; anything else throws.
// This is the check that kills parseWaypointType's silent NODE fallback above.
WaypointType botCsvWaypointType(const BotCsvTable& t, size_t row, const std::string& col);

// ---- NPC approach reservations (Phase 8) — type + constant shared by engine modules ----
struct ApproachReservation {
	uint32_t guid = 0;
	int64_t expiresAt = 0;
};
// Must cover the WHOLE walk, not just the decision. The claim is stamped once, when the NPC
// candidate is chosen, and its job is to stop two bots converging on the same counter spot.
// At 45s that held only while NPC visits were capped at 40 tiles on one floor; visits are now
// eligible town-wide (150 tiles, 7 floors) with a 240s planner walk budget, so a 45s claim
// expired mid-walk on exactly the long cross-floor visits the planner exists for — and another
// bot could then legally claim the same tile while the first was still en route.
//
// Matches the planner budget in bot_tick.cpp (240s) plus the NPC dwell (up to 60s) and slack.
// The claim is also released explicitly now on every abandonment path (see clearPlannerWalk), so
// a generous TTL no longer means a long-lived leak.
constexpr int64_t APPROACH_RESERVE_MS = 300000;

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// 2026-06-12: single-shot force-wake exemption from the density gate. Set immediately
// before an EXPLICIT wake (cast-viewer login via getHibernatedBotGuidByName, partyhunt
// support assembly, /cavebot wake admin command); consumed (cleared) by the next
// shouldGateWake call regardless of guid match, so it can never linger past one wake
// attempt. Without this, the outerLimitPct=0 band rule turns those paths into
// deterministic permanent failures for any bot >midRadius from all anchors (the old
// outer cap only failed them under real density pressure). A cast-woken bot becomes
// an anchor itself on viewer attach, so the bypass is self-consistent. Same file-scope
// thread_local pattern + rationale as s_inPartyCascade above.
inline thread_local uint32_t s_forceWakeGuid = 0;

// BOT_AMBIENT_ROAM: single-shot "this wake is a roam injection" flag. Same contract and the same
// unconditional-reset discipline as s_forceWakeGuid directly above, and for the same reason — a
// flag that survives one gate decision would hand the elevated limit to an unrelated proximity
// wake, of which the Lua loop fires up to 5 every 300ms.
//
// It is NOT a second force flag. s_forceWakeGuid bypasses the density cap outright (an operator
// asked for this bot); s_roamWakeGuid raises the cap by botRoamReserveSlots and requires the
// roam-specific reserve arm to pass as well. Roam injection must therefore never set BOTH.
//
// Consumed alongside s_forceWakeGuid at the very top of shouldGateWake, BEFORE either early
// return. wakeBot also has three refusals that run before shouldGateWake is reached at all
// (poisoned data, unknown guid, not hibernated), so the injector clears this unconditionally
// after its wakeBot call too — see injectRoamBot.
inline thread_local uint32_t s_roamWakeGuid = 0;

// #80 guild assist: single-shot "this wake is an ally the operator NAMED in `guilds assisttest`" flag.
// It only lets that wake through `wakeproximity off` (counted as `forced` there); it bypasses nothing
// else: an assist wake is an ordinary proximity wake, so the in-view guard stages it off-screen (or
// holds it), the density cap and the z rule apply. Organic assist wakes never set it, so the test
// scope keeps them out. Set immediately before wakeBot and cleared right after it by the caller.
inline thread_local uint32_t s_assistWakeGuid = 0;
// #80 round 13: the assist density reserve (botGuildAssistDensityReserve). Single-shot like the flags
// above: the guid of an assist wake its call may still take over the density cap (and past the
// density backoff); shouldGateWake reads and clears it at its top. s_assistDensityOver is the answer:
// set true when the cap WOULD have refused that wake and the reserve let it through (reset by the
// caller before wakeBot). Nothing else is bypassed: the in-view guard and the z rule still apply.
inline thread_local uint32_t s_assistReserveGuid = 0;
inline thread_local bool s_assistDensityOver = false;
// #315: single-shot "this wake is an `inview test` hook wake" flag (bot_inview.cpp). The wake is an
// ordinary AMBIENT proximity wake to the in-view guard -- that is the thing under test, so a pin does
// not make it explicit -- but it passes `wakeproximity off`, the #261 settle window, the density
// backoff and the density cap, so a test round can trigger it at will. Read and cleared at the top of
// wakeBot; set by the hook immediately before the call.
inline thread_local uint32_t s_inViewTestWakeGuid = 0;

// BOT_LIVENESS (2026-06-13): single-shot "is this a proximity (walk-by / cast-watch)
// wake?" flag, consumed (read + reset to true) at the top of wakeBot. Set false by the
// TELEPORT path (wakeBotsInRadius) and EXPLICIT paths (wakeAllHibernatedBots, /cavebot
// wake, partyhunt assembly/spectate) immediately before their wakeBot call; the party
// cascade re-asserts the parent's value before each member wake. Default true so the
// Lua proximity loop (Game.botWake) and the cast-viewer login wake (naturally excluded
// because the watched bot is not yet an anchor) get the proximity treatment. Only the
// proximity path does off-screen relocation + login sparkle + the short quiet window.
// Same set-immediately-before-wakeBot contract as s_forceWakeGuid. Dispatcher-only.
inline bool s_proximityWake = true;

// #255: test-scope wake switch. `/cavebot wakeproximity off` stops every AMBIENT wake -- the ones
// an observer causes just by being there -- so a cast-watched or GM test wakes only the bots it
// names. Runtime debug switch like `botyield` (#166): not a config.lua tunable, default ON (= the
// unchanged model), and reset to ON at every engine load.
//   suppressed while off: prox  = Lua proximity loop offers (bot_hibernation.lua, 100-tile z-blind
//                                  ring around every real player and every cast-watched bot)
//                         burst = Game::internalTeleport / `probe teleport` 100-tile wake burst
//                         roam  = ambient-roam injection next to an anchor (bot_roam.cpp)
//                         other = any remaining non-explicit wake (none known today)
//   still allowed:        forced  = s_forceWakeGuid: cast camera login by name, /cavebot wake,
//                                   probe on, wake_all, party-hunt assembly (partyhunt command or
//                                   an awake bot's own autonomous party hunt), bed `wake`
//                         cascade = s_inPartyCascade: the rest of an allowed bot's own party
//                         pinned  = s_debugPinned (debug pin / probe on)
//                         bed     = a sleeper's own bed timer (no observer involved)
// Bots already awake are NOT put to sleep by turning it off (the Lua hysteresis keeps any bot near
// an anchor awake); run `/cavebot hibernateall` first for a clean floor.
inline bool s_wakeProximityOn = true;
// #109 scale test: `/cavebot keepawake on [<minutes>]` (admin, a lease like `wakeproximity off`).
// While on, tick() wakes every active hibernated bot (KEEPAWAKE_WAKES_PER_TICK per tick, forced, so
// no density/proximity gate holds it) and hibernateBot refuses every ambient path (Lua hysteresis,
// roam, bed, trade, party cascade start); only `/cavebot <bot> hibernate` and `hibernateall` pass.
// `off` or the lease end hands the bots back to the normal hysteresis. Resets to off at engine load.
// Telemetry: [KEEPAWAKE] on/off/expiry + a 60 s line (awake=, hibernated=, woken=, refused=).
inline int64_t s_keepAwakeUntilMs = 0; // 0 = off
inline int64_t s_keepAwakeSinceMs = 0;
inline int64_t s_keepAwakeLogMs = 0;
inline uint64_t s_keepAwakeWoken = 0;
inline uint64_t s_keepAwakeWakeFail = 0;
inline uint64_t s_keepAwakeRefused = 0;
constexpr int32_t KEEPAWAKE_DEFAULT_MIN = 180;
constexpr int32_t KEEPAWAKE_MAX_MIN = 480;
constexpr uint32_t KEEPAWAKE_WAKES_PER_TICK = 3;
struct WakeProxStats {
	uint32_t prox = 0, burst = 0, roam = 0, other = 0;            // suppressed wake offers
	uint32_t burstEvents = 0;                                       // suppressed teleport bursts
	uint32_t forced = 0, cascade = 0, pinned = 0, bed = 0;          // allowed (granted-or-not) offers
	uint32_t strictCascade = 0, strictParty = 0;                    // #261 strict: suppressed cascades / party tries
	std::unordered_set<uint32_t> proxBots;                          // distinct bots behind `prox`
};
inline void wakeProxAdd(WakeProxStats& into, const WakeProxStats& w) {
	into.prox += w.prox; into.burst += w.burst; into.roam += w.roam; into.other += w.other;
	into.burstEvents += w.burstEvents;
	into.strictCascade += w.strictCascade; into.strictParty += w.strictParty;
	into.forced += w.forced; into.cascade += w.cascade; into.pinned += w.pinned; into.bed += w.bed;
	into.proxBots.insert(w.proxBots.begin(), w.proxBots.end());
}
inline WakeProxStats s_wakeProx60s;   // reset by the 60s [WAKEPROX] line
inline WakeProxStats s_wakeProxTotal; // since the switch last went off
inline int64_t s_wakeProxOffSinceMs = 0;
inline std::unordered_map<uint32_t, int64_t> s_wakeProxAudNext; // guid -> next suppressed-wake audit record
inline constexpr int64_t WAKEPROX_AUD_EVERY_MS = 30000;
// #251: per-bot rate limit for safePlacementTail's "[TPSAFE] <site> could not place" warning. One
// line per bot per window, carrying how many were folded into it; s_tpSafeLastResort (the 5-min
// [TPSAFE] lastResort= summary) still counts every occurrence.
struct TpSafeWarnThrottle {
	int64_t nextMs = 0;
	uint32_t suppressed = 0;
};
inline std::unordered_map<uint32_t, TpSafeWarnThrottle> s_tpSafeWarnThrottle;
inline constexpr int64_t TPSAFE_WARN_EVERY_MS = 30000;
// #277: a party member for which no safe position near the leader exists right now. It stays where it
// is and retries every PARTY_POS_RETRY_MS. Acceptance: every [PARTY_POS] wait has a resolved line,
// with waitedMs <= 30000.
struct PartyPosWait {
	int64_t sinceMs = 0;
	int64_t lastMs = 0;
	int64_t nextTryMs = 0;
	int64_t nextLogMs = 0;
	uint32_t tries = 0;
	const char* site = "";
};
inline std::unordered_map<uint32_t, PartyPosWait> s_partyPosWait;
inline constexpr int64_t PARTY_POS_RETRY_MS = 1000;
inline constexpr int64_t PARTY_POS_WIDE_AFTER_MS = 15000;
inline constexpr int64_t PARTY_POS_EPISODE_GAP_MS = 10000; // no try for this long = a new episode
// Test hook `/cavebot partypos force <sec>`: every placement search answers "no position" until then.
inline int64_t s_partyPosForceUntilMs = 0;
// #261 item 1: `off` is a lease, not a latch. A hard-killed harness runner never reaches its
// `wakeproximity on` step, and the switch used to stay off until the next restart or reload --
// production liveness dark with nobody noticing. Every `off` now carries a window (default
// WAKEPROX_DEFAULT_OFF_MIN, `off <minutes>` sets it, a repeated `off` re-arms it); when it runs out
// tick() turns the switch back on with a [WAKEPROX] warning. 0 = no lease (switch is on).
inline int64_t s_wakeProxOffUntilMs = 0;
inline int32_t s_wakeProxWindowMin = 0;
inline constexpr int32_t WAKEPROX_DEFAULT_OFF_MIN = 120;
inline constexpr int32_t WAKEPROX_MAX_OFF_MIN = 1440;
// #261 item 2: `off strict` also suppresses party co-wake. Normal `off` keeps the leader cascade
// (a watched party bot without its party is not normal behaviour), which lets a camera on a
// full-party bot pull 4-5 more awake. Strict trades that realism for a hard awake count:
//   - the wakeBot party cascade is skipped (counted `strictCascade`): a watched LEADER wakes alone
//     and hunts on with its supports asleep in the pool; a watched SUPPORT wakes alone and, finding
//     its leader hibernated, leaves the party hunt on its first tick (doPartyHunt ->
//     exitPartyHuntMode, the same path as a leader that logged out);
//   - an awake bot does not start a NEW live party hunt from its reroll (counted `strictParty`),
//     because that path force-wakes up to 4 recruits. Hibernated bots still form virtual parties.
// Explicit `partyhunt` / `<bot> wake` commands are unaffected. Cleared whenever the switch goes on.
inline bool s_wakeProxStrict = false;
// Owner report 2026-11-25 (#261 scope): turning the switch back on made bots POP IN inside a real
// player's view. While off, the proximity loop's offers were refused, so bots kept walking
// (virtually) into the watcher's screen; on `on` they all woke at once where they stood, and a
// non-route bot (IDLE/DWELLING/TRAVELING: chooseWakePosition has no route to rewind) materialises
// on-screen with the login sparkle. Normally such a bot is woken 100 tiles out, long before it
// is in view. Settle window: for WAKEPROX_SETTLE_MS after the switch goes on, a bot that was
// suppressed during the off period is woken by the proximity loop only while its position is
// OFF every anchor's screen (botVisibleFrom box + WAKE_VISIBLE_MARGIN); an in-view offer is held
// (it stays hibernated, i.e. exactly as invisible as it already was) and re-offered later.
// Forced, cascade, roam and burst wakes are not held. Entries leave on a granted wake.
inline std::unordered_set<uint32_t> s_wakeProxSettle;
inline int64_t s_wakeProxSettleUntilMs = 0;
inline uint32_t s_wakeProxSettleHeld60s = 0;
inline std::unordered_set<uint32_t> s_wakeProxSettleHeldBots;
inline constexpr int64_t WAKEPROX_SETTLE_MS = 600000;
// Same report: `hibernateall` (and the harness `WAKEPROX: off` preamble, which sends it) hibernated
// bots standing in front of a real player -- they vanished. It now skips every bot any anchor can
// see (wouldBeSeenByAnchor, WAKE_VISIBLE_MARGIN) and every cast-watched bot; count of the last call.
inline uint32_t s_hibAllSkippedVisible = 0;
// #276: pinned bots `hibernateall` skipped in its last call (a pin means no hibernation; only a
// command that NAMES the bot -- `/cavebot <bot> hibernate` -- puts a pinned bot to sleep).
inline uint32_t s_hibAllSkippedPinned = 0;
// #276: hibernate refusals for pinned bots. Total since engine load (in `pin status`) and the
// per-bot count + last-log stamp behind the rate-limited `[PIN] hibernate skipped` journal line.
inline uint64_t s_pinHibSkipsTotal = 0;
struct PinHibSkip { uint64_t count = 0; int64_t lastLogMs = 0; };
inline std::unordered_map<uint32_t, PinHibSkip> s_pinHibSkips;

// #275: in-view guard. In normal operation no bot may materialise on, or vanish from, the screen of a
// real player or cast viewer. Runtime A/B switch `/cavebot inview on|off|status` (botyield /
// wakeproximity pattern): not a config.lua key, default ON, reset to ON at every engine load. OFF =
// the pre-#275 model byte for byte, except that the [INVIEW] counters still run, which is what lets
// the A/B compare both arms on the same binary. Implementation: bot_inview.cpp (+ the BFS in
// bot_zgraph.cpp). With the guard on:
//   WAKE (ambient: Lua proximity loop, teleport burst, roam, party cascade). A bot whose position an
//     anchor could see is not materialised there. In order:
//       1. "fresh" anchor: an anchor that appeared or jumped (login, camera login, teleport, floor
//          change) within INVIEW_FRESH_MS gets the bots on its new screen with its map load, as the
//          teleport burst always did. Not a pop-in for that viewer; refused if a NON-fresh anchor
//          can see the tile too.
//       2. boat/carpet arrival (TRAVELING phase "teleported"): materialises on the dock with the
//          travel teleport effect, which is exactly what an NPC passage looks like.
//       3. route walk-in: rewind along the route the bot is on (hunt patrol/leaving/travel-to,
//          Adventurer's Stone, any city route) to the nearest off-screen NODE, up to
//          INVIEW_REWIND_TILES -- the existing BOT_LIVENESS walk-in, extended past HUNTING.
//       4. staged walk-in (IDLE / DWELLING, no special run): the nearest off-screen tile the bot
//          can walk from (BFS out of its position, findInViewStagingTile), then a planner walk back
//          to where it was; a dweller resumes its dwell on arrival (s_inViewWalkIn).
//          #312: when the bot's own floor is all on screen, the search goes on across walk-on floor
//          changes (findInViewStagingTileZ), for every staged kind.
//       4c. phase walk-in (#312; HUNTING PREPARING/RESUPPLYING, and a patrol/leaving/travel-to bot
//          staged on another floor): like 4b below, the bot keeps its state and phase and doHunting
//          walks it back first (tickInViewPhaseWalkIn).
//       4b. travel walk-in (#287; TRAVELING, any phase but "teleported", sub-switch
//          s_inViewTravelWalkIn): the same off-screen staging tile, but the bot stays TRAVELING in
//          its phase. doTraveling first walks it back to where it was (tickInViewPhaseWalkIn) and
//          only then resumes the phase machine from that tile -- the tile the virtual twin had it
//          on, so the journey goes on exactly as an unguarded wake would have resumed it. An
//          at_boat bot greets the captain anew on arrival.
//       4d. teleport arrival (#315; not a cascade member): the bot is in a room no walk leaves off
//          screen (the Thais Adventurers' Guild, reached only by the Adventurer's Stone; any room whose
//          way in is a map teleport). It materialises ON a teleport landing it can walk from (the
//          stone's (32210,32300,6), or the destination of a map teleport whose source no anchor
//          sees) with the stock CONST_ME_TELEPORT, exactly what a stone/teleport user looks like,
//          then walks back (IDLE/DWELLING), or restarts its stone trip from the entry (an
//          Adventurer's Stone trip). One arrival per landing per INVIEW_TPARRIVE_GAP_*.
//       5. otherwise HOLD: the wake is refused (the bot stays exactly as invisible as it is), its
//          virtual life goes on, and it is re-offered after INVIEW_HOLD_BACKOFF_MS.
//     Party cascade members cannot be held (a party must not split): they get 3/4 or pop in.
//     #312: so the INITIATOR of a co-wake is held instead (s_inViewHoldOtherUntil) when any hibernated
//     member an anchor sees has no off-screen walk-in: the whole party stays hibernated together.
//   LANDING (#312). chooseWakePosition can move a bot (unsafe virtual tile, occupied plan tile) onto a
//     screen the guard never approved; wakeBot re-plans from that landing before the bot leaves the
//     pool, and holds it if no walk-in exists.
//   HIBERNATE. hibernateBot refuses a bot an anchor can see (and a party leader whose cascade would
//     take an in-view member) unless the caller tagged it explicit (s_hibernatePath: admin, bed).
//     The bot is not its own anchor there (#312: a camera bot whose viewer just left), and a deferred
//     rescue whose landing is on screen is applied off-world instead of flushed onto that screen.
//     The population scheduler does not log out a bot on screen.
//   TRAVEL. An awake bot that boards (the engine's own board teleport) shows the NPC-travel
//     teleport effect at both ends.
inline bool s_inViewGuardOn = true;
// #287: sub-switch of the guard for TRAVELING bots (`/cavebot inview travel on|off`). Off = the #275
// model, where a TRAVELING bot with no off-screen route node behind it is held. Back to on at every
// engine load, like the guard itself.
inline bool s_inViewTravelWalkIn = true;
inline constexpr int64_t INVIEW_TRAVEL_WALKIN_MAX_MS = 90000;   // give up and resume from where it stands
inline constexpr int64_t INVIEW_VISIBLE_SAMPLE_MS = 5000;       // visible-bot census cadence
inline constexpr int32_t INVIEW_STAGE_MAX_DZ = 2;               // findInViewStagingTileZ: floors from the bot
inline int64_t s_inViewSinceMs = 0;          // when the switch last changed (0 = since engine load)
inline constexpr int64_t INVIEW_FRESH_MS = 1500;
inline constexpr int32_t INVIEW_FRESH_JUMP_TILES = 3;   // per anchor refresh (~100 ms): more is a jump
inline constexpr int32_t INVIEW_REWIND_TILES = 24;
inline constexpr int32_t INVIEW_STAGE_RADIUS = 24;
inline constexpr uint32_t INVIEW_STAGE_BUDGET = 4000;  // BFS tiles per search (~0.5 ms)
inline constexpr int64_t INVIEW_HOLD_BACKOFF_MS = 5000;
// #315 (1): teleport arrival. One arrival per landing tile per 6-15 s (a stone/teleport user every few
// seconds at most), so a room's held dwellers trickle in rather than appear as a burst.
inline constexpr int64_t INVIEW_TPARRIVE_GAP_MIN_MS = 6000;
inline constexpr int64_t INVIEW_TPARRIVE_GAP_MAX_MS = 15000;
// The landing search and `inview tpscan` flood wider than the staging BFS: the Adventurers' Guild is
// ~30x41 tiles over two floors, so a dweller can be 30+ tiles from the stone's landing.
inline constexpr int32_t INVIEW_TPARRIVE_RADIUS = 40;
inline constexpr uint32_t INVIEW_TPARRIVE_BUDGET = 10000;
inline std::unordered_map<uint64_t, int64_t> s_inViewTpArriveNext; // packPosU64(arrival) -> not before
struct InViewStats {
	// wake: in-view materialisations by kind
	uint32_t popin = 0;          // materialised on a non-fresh anchor's screen (the defect)
	uint32_t popinExplicit = 0;  // ... by an explicit wake (camera by name, /cavebot wake, pin, bed): not normal operation
	uint32_t fresh = 0;          // visible only to a fresh anchor (arrived with its map load)
	uint32_t boat = 0;           // boat/carpet arrival on the dock, with the travel effect
	uint32_t walkinRoute = 0, walkinStage = 0, walkinCascade = 0;  // relocated off-screen
	uint32_t walkinTravel = 0;   // #287: TRAVELING bot staged off-screen, walks back, then resumes its phase
	uint32_t travelArrived = 0, travelAbandoned = 0;  // ... how those walk-ins ended
	// #287: awake bots an anchor can see (exact viewport, cameras themselves excluded), sampled every
	// INVIEW_VISIBLE_SAMPLE_MS while an anchor is online: is a hub emptier with the guard on?
	uint32_t visSamples = 0, visSum = 0, visMax = 0;
	uint32_t held = 0;           // in-view wake offers refused (re-offered later)
	uint32_t holdStarts = 0;     // distinct hold episodes (a bot's first refusal after a wake/backoff)
	std::unordered_set<uint32_t> heldBots;
	// #315 (4): REAL wakes only. stageSearches = walk-ins the staging search placed off screen (counted
	// when the bot materialises); stageFails = real wakes whose search found no off-screen tile (a hold,
	// a cascade member, a teleport arrival). The old per-plan numbers, which also counted the plans of
	// wakes the density cap then refused and the party pre-check's member plans, are stagePlans/
	// stagePlanFails/stagePlanZ.
	uint32_t stageSearches = 0, stageFails = 0;
	uint32_t stagePlans = 0, stagePlanFails = 0, stagePlanZ = 0;
	// hibernate / logout
	uint32_t vanish = 0;          // removed while an anchor could see it (the defect)
	uint32_t vanishExplicit = 0;  // ... by an explicit path (admin hibernate, bed sleep)
	uint32_t hibRefused = 0;      // guard refused an in-view hibernate
	uint32_t cascadeRefused = 0;  // guard refused a leader whose cascade had an in-view member
	uint32_t deactSkipped = 0;    // population scheduler skipped an on-screen bot
	uint32_t boardFx = 0;         // boat/carpet board teleports given the travel effect
	// #312
	uint32_t landingReplan = 0, landingHeld = 0;  // (1) wake landing moved on screen: re-planned / held
	uint32_t stageZ = 0;          // (2) staged on another floor (findInViewStagingTileZ), any kind; #315: real walk-ins only
	uint32_t walkinPhase = 0, phaseArrived = 0, phaseAbandoned = 0;  // (2) HUNTING phase walk-ins
	uint32_t cascadeHeld = 0;     // (4) offers held because a party member could not be placed off screen
	uint32_t rescueOffWorld = 0;  // (3) hibernate applied an in-view deferred rescue off-world
	// #315
	uint32_t tpArrive = 0;        // (1) materialised on a teleport landing with the teleport effect
	uint32_t tpArriveCool = 0;    // (1) ... offers held because that landing's arrival gap had not passed
	uint32_t partyOwn = 0;        // (2) a lone party support's own offer staged it with the cascade plan
	uint32_t testWakes = 0;       // (3/5) `inview test` hook wakes
};
inline void inViewAdd(InViewStats& into, const InViewStats& s) {
	into.popin += s.popin; into.popinExplicit += s.popinExplicit; into.fresh += s.fresh; into.boat += s.boat;
	into.walkinRoute += s.walkinRoute; into.walkinStage += s.walkinStage; into.walkinCascade += s.walkinCascade;
	into.walkinTravel += s.walkinTravel; into.travelArrived += s.travelArrived; into.travelAbandoned += s.travelAbandoned;
	into.visSamples += s.visSamples; into.visSum += s.visSum; into.visMax = std::max(into.visMax, s.visMax);
	into.held += s.held; into.holdStarts += s.holdStarts;
	into.heldBots.insert(s.heldBots.begin(), s.heldBots.end());
	into.stageSearches += s.stageSearches; into.stageFails += s.stageFails;
	into.stagePlans += s.stagePlans; into.stagePlanFails += s.stagePlanFails; into.stagePlanZ += s.stagePlanZ;
	into.tpArrive += s.tpArrive; into.tpArriveCool += s.tpArriveCool; into.partyOwn += s.partyOwn;
	into.testWakes += s.testWakes;
	into.vanish += s.vanish; into.vanishExplicit += s.vanishExplicit; into.hibRefused += s.hibRefused;
	into.cascadeRefused += s.cascadeRefused; into.deactSkipped += s.deactSkipped; into.boardFx += s.boardFx;
	into.landingReplan += s.landingReplan; into.landingHeld += s.landingHeld; into.stageZ += s.stageZ;
	into.walkinPhase += s.walkinPhase; into.phaseArrived += s.phaseArrived; into.phaseAbandoned += s.phaseAbandoned;
	into.cascadeHeld += s.cascadeHeld; into.rescueOffWorld += s.rescueOffWorld;
}
inline InViewStats s_inView60s;    // reset by the 60s [INVIEW] line
inline InViewStats s_inViewTotal;  // since the switch last changed
// #feast-wins: guid -> until (ms). A bot in a live King Chuck's feast round decides every engine tick (200 ms) instead of its
// IDLE/DWELLING cadence (standing = 1 s): a beer elemental (speed 190) closes a tile in ~0.4 s. Read by isTickDue, set by the feast branch.
inline std::unordered_map<uint32_t, int64_t> s_evFastTickUntil;
inline std::unordered_map<uint32_t, int64_t> s_inViewHoldUntil;   // guid -> re-offer not before
inline std::unordered_map<uint32_t, int64_t> s_inViewHoldLogNext; // guid -> next [INVIEW] held line
// #312: holds whose reason is not the bot's own tile (its wake landing moved on screen, or a party
// member that cannot be placed off screen). They back off even while the bot's own tile is off screen.
inline std::unordered_map<uint32_t, int64_t> s_inViewHoldOtherUntil;
// A staged walk-in in flight: walk back to `target`; a dweller resumes DWELLING there until
// `dwellUntil`. Dropped on arrival, on hibernate, and when walkTarget no longer matches.
struct InViewWalkIn {
	Position target;               // where the bot was when it woke (its virtual position)
	int64_t dwellUntil = 0;
	bool wasDwelling = false;
	int64_t sinceMs = 0;
	// An IDLE bot that was on its way somewhere carries on there after the walk-in.
	bool hadWalk = false;
	Position walkTarget;
	const BotPOI* poi = nullptr;
	std::string pendingNavDest;
	int64_t lockerUntil = 0;       // a depot-locker wait (s_depotLockerRerollTime) resumed on arrival
	// #287: a TRAVELING bot's walk-in. The bot keeps its state and phase; doTraveling walks it to
	// `target` (tickInViewPhaseWalkIn) before the phase machine runs. Dropped if the phase changes.
	// #312: `travel` = any phase-preserving walk-in; `hunt` = a HUNTING bot's (doHunting runs it, and
	// `huntPhase` is the phase it must still be in).
	bool travel = false;
	std::string travelPhase;
	Position stagedAt;
	bool hunt = false;
	HuntPhase huntPhase = HuntPhase::PREPARING;
};
inline std::unordered_map<uint32_t, InViewWalkIn> s_inViewWalkIn;
// Per-anchor freshness, keyed by creature id (refreshAnchorsIfStale). freshUntil > now = the anchor
// appeared or jumped within INVIEW_FRESH_MS. currentAnchorFresh_ parallels currentAnchorPts_.
struct InViewAnchorTrack {
	Position lastPos;
	int64_t freshUntilMs = 0;
	int64_t seenAtMs = 0;
};
inline std::unordered_map<uint32_t, InViewAnchorTrack> s_inViewAnchorTrack;
inline std::vector<uint8_t> s_inViewAnchorFresh; // index-parallel to currentAnchorPts_
inline std::vector<uint32_t> s_inViewAnchorIds;  // #312: creature id per anchor, index-parallel (0 = roam debug)
// Single-shot hibernate-path tag, set by a caller immediately before hibernateBot and consumed at its
// top (same contract as s_proximityWake). nullptr = the Lua hysteresis loop (Game.botHibernate).
inline const char* s_hibernatePath = nullptr;

// ---- Teleport wake: fast tier for bots the arriving player can actually SEE ----
//
// A woken bot APPEARS immediately -- wakeBot materialises it synchronously inside the burst loop
// (internalPlaceCreature then BOT_TELEPORT), in the same dispatcher task as the player's own map
// redraw. What wakeQuietTicks delays is only its first AI TICK, so a bot with a long quiet window
// stands there as a statue: visibly present, completely still.
//
// Teleport wakes previously took the LONG stagger, 3 + (guid*7)%30 ticks at 100ms = 300ms..3.2s,
// while merely walking past a bot gave it 1 + (guid*7)%4 = 100..400ms. That is backwards: arriving
// somewhere is exactly when the world most needs to look alive, and it is what the operator
// reported as "standing still for a second, 2 or 3".
//
// The long stagger was correct when it was written: every wake then carried a synchronous
// 997-name IN query (PlayerBadge::getPlayersInfoByAccount) costing 10-15ms on the dispatcher, so
// compressing a burst meant compressing that blocking too. That query is gone (measured 661 per
// 30 minutes -> 0), which is what makes a fast tier affordable now.
//
// Scope is deliberately narrow: ONLY the quiet window changes, and only for bots inside the
// arriving player's viewport. Selection order, density caps and the population are untouched, so
// exactly the same bots wake -- they simply stop being statues where it shows.
inline Position s_burstCenter {};
inline bool s_burstCenterValid = false;

// Margin on the visible box. 0 = strictly on screen. 2 hedges against the player's first step
// revealing a frozen bot at the edge, matching WAKE_OFFSCREEN_MARGIN elsewhere.
inline constexpr int WAKE_VISIBLE_MARGIN = 2;

// Exact ProtocolGame::canSee box against ONE position, plus the surface/underground rules.
//
// A plain radius check will not do: candidate collection is deliberately z-agnostic, so a bot 3
// tiles away but 5 floors down would qualify while being completely invisible. And this must test
// the BURST CENTRE, not the anchor list -- wouldBeSeenByAnchor asks "can ANY anchor see this",
// which would fast-tier a bot sitting on some distant cast viewer's screen.
inline bool botVisibleFrom(const Position& eye, const Position& p, int margin = WAKE_VISIBLE_MARGIN) {
	if (eye.z <= MAP_INIT_SURFACE_LAYER) {
		if (p.z > MAP_INIT_SURFACE_LAYER) {
			return false;  // surface eye cannot see underground
		}
	} else if (std::abs(static_cast<int>(eye.z) - static_cast<int>(p.z)) > MAP_LAYER_VIEW_LIMIT) {
		return false;      // underground eye sees only +/- MAP_LAYER_VIEW_LIMIT floors
	}
	const int offsetz = static_cast<int>(eye.z) - static_cast<int>(p.z);  // signed: a uint8 diff wraps
	const int px = static_cast<int>(p.x), py = static_cast<int>(p.y);
	const int ex = static_cast<int>(eye.x), ey = static_cast<int>(eye.y);
	return px >= ex - MAP_MAX_CLIENT_VIEW_PORT_X + offsetz - margin
		&& px <= ex + (MAP_MAX_CLIENT_VIEW_PORT_X + 1) + offsetz + margin
		&& py >= ey - MAP_MAX_CLIENT_VIEW_PORT_Y + offsetz - margin
		&& py <= ey + (MAP_MAX_CLIENT_VIEW_PORT_Y + 1) + offsetz + margin;
}

// Fast tier: 1..2 ticks = 100-200ms. Floored at 1, never 0 -- quiet==0 skips the fast path in
// tick() entirely and drops the bot into the isTickDue phase wait, which is up to TICK_FREQ_IDLE
// (10 ticks = 1s) and therefore SLOWER than 1.
inline constexpr uint8_t WAKE_QUIET_VISIBLE_BASE_TICKS = 1;
inline constexpr uint8_t WAKE_QUIET_VISIBLE_SPREAD_TICKS = 2;

// #260: z-aware wake proximity. The two DISTANCE wakes -- the Lua monitor's 100-tile ring
// (bot_hibernation.lua, wake branch only) and the teleport burst (wakeBotsInRadius) -- were z-blind,
// so a z7 hub woke bots on z11/z15 nobody could see (6-15 % of a burst in the #255 A/B). The floor
// rule is botVisibleFrom's: a surface anchor (z <= 7) wakes only surface bots; an underground anchor
// wakes bots within +/- MAP_LAYER_VIEW_LIMIT floors. Every bot an anchor can SEE passes it, so no
// visible bot is left asleep. Keep-awake (hysteresis) stays z-blind: nothing awake vanishes.
// Explicit wakes (cast camera, /cavebot wake, party, bed, roam, pins) never pass through here.
// Runtime A/B switch `/cavebot wakez on|off|status`, default on, resets at every engine load; the
// Lua monitor reads it with `wakez status` (WAKEZ_LUA_POLL in bot_hibernation.lua).
inline bool s_wakeZRuleOn = true;
inline uint64_t s_wakeZBurstCand = 0, s_wakeZBurstSkipped = 0;   // cumulative, teleport bursts
inline bool wakeZReachable(const Position& anchor, const Position& p) {
	if (anchor.z <= MAP_INIT_SURFACE_LAYER) {
		return p.z <= MAP_INIT_SURFACE_LAYER;
	}
	return std::abs(static_cast<int>(anchor.z) - static_cast<int>(p.z)) <= MAP_LAYER_VIEW_LIMIT;
}
// #386 (#371 follow-up): the rule above is checked on the bot's position BEFORE the wake, but
// chooseWakePosition can land it on another floor (a route walk-back to an upstream node, the temple
// fallback): Thais burst, Tarl Welch woke on z8 on a route waypoint under a z7 anchor. wakeBot re-checks
// the rule on the LANDING when it is on another floor than the bot was (distance wakes only: Lua proximity
// and teleport burst; never an in-view walk-in plan, whose cross-floor staging is designed to walk in).
// A rejected landing is replaced by a free safe tile next to the virtual position on its own floor; when
// there is none the wake is held for WAKEZ_LANDING_HOLD_MS (the virtual life goes on). Telemetry
// `[WAKEZ] landing-reject ... -> alt|hold|kept`, counters on `/cavebot wakez status`.
inline constexpr int32_t WAKEZ_LANDING_RING = 100;        // = bot_hibernation.lua DISTANCE_TILES
inline constexpr int64_t WAKEZ_LANDING_HOLD_MS = 5000;
inline uint64_t s_wakeZLandingReject = 0, s_wakeZLandingAlt = 0, s_wakeZLandingHeld = 0, s_wakeZLandingKept = 0;
inline std::unordered_map<uint32_t, int64_t> s_wakeZLandingHoldUntil;   // guid -> no re-offer before

// #303: cast-camera budget for player-proximity weighting. A cast-watched bot is a proximity anchor,
// and the bias (hunt pick, travel destination, travel share, POI pick) had no bound: two harness
// cameras in Roshamuul drew 319 distinct bots there in 24 min. Real players keep the uncapped bias;
// a CAMERA anchor attracts at most s_proxCamCap distinct bots per s_proxCamWindowMs, after which it
// is invisible to the bias for every bot it has not already drawn (those may keep going there).
// With `wakeproximity off` (test scope) cameras attract nobody. Bias only: wakes, visibility,
// density caps and roam still see every anchor. `/cavebot proxcam on|off|cap N|window S|status`,
// default on/20/600 s, resets at every engine load. Telemetry `[PROXCAM]`, and cam_* on the 60 s
// `[PROXBIAS] summary` line.
inline bool s_proxCamCapOn = true;
inline int32_t s_proxCamCap = 20;
inline int64_t s_proxCamWindowMs = 600000;
// Camera creature id per entry of currentAnchorPts_ (0 = a real player or the debug anchor),
// filled by refreshAnchorsIfStale in the same loop; s_anchorCamCount = how many are cameras.
inline std::vector<uint32_t> s_anchorCamId;
inline uint32_t s_anchorCamCount = 0;
struct ProxCamBudget {
	int64_t windowStartMs = 0;
	std::unordered_set<uint32_t> bots;   // distinct bots drawn this window
	bool fullLogged = false;
};
inline std::unordered_map<uint32_t, ProxCamBudget> s_proxCamBudget;   // camera creature id -> budget
inline uint64_t s_proxCamCharged60s = 0;   // new bots drawn by cameras (60 s, reset by the summary)
inline uint64_t s_proxCamDenied60s = 0;    // bias calls that skipped a full camera (60 s)

// May the bias steer `guid` toward camera `camId` now? Real players (camId 0) always.
inline bool proxCamEligible(uint32_t camId, uint32_t guid, int64_t now) {
	if (camId == 0) return true;
	if (!s_wakeProximityOn) return false;
	if (!s_proxCamCapOn) return true;
	if (s_proxCamCap <= 0) return false;
	const auto it = s_proxCamBudget.find(camId);
	if (it == s_proxCamBudget.end() || now - it->second.windowStartMs >= s_proxCamWindowMs) return true;
	return it->second.bots.count(guid) > 0 || static_cast<int32_t>(it->second.bots.size()) < s_proxCamCap;
}

// minChebToAnchor for the proximity BIAS: z-agnostic Chebyshev to the nearest anchor that may
// attract `guid` (see proxCamEligible). -1 when none may. camOut = that anchor's camera id (0 = real).
// No cameras online -> exactly minChebToAnchor (one extra compare per call).
inline int32_t proxBiasCheb(const std::vector<Position>& anchors, const Position& p, uint32_t guid,
                            uint32_t* camOut = nullptr) {
	int32_t best = -1;
	uint32_t bestCam = 0;
	const bool cams = s_anchorCamCount > 0 && s_anchorCamId.size() == anchors.size();
	const int64_t now = cams ? OTSYS_TIME() : 0;
	for (size_t i = 0; i < anchors.size(); ++i) {
		const uint32_t cam = cams ? s_anchorCamId[i] : 0;
		if (cam != 0 && !proxCamEligible(cam, guid, now)) {
			s_proxCamDenied60s++;
			continue;
		}
		const Position& a = anchors[i];
		const int32_t d = std::max(std::abs(static_cast<int32_t>(p.x) - static_cast<int32_t>(a.x)),
		                           std::abs(static_cast<int32_t>(p.y) - static_cast<int32_t>(a.y)));
		if (best < 0 || d < best) {
			best = d;
			bestCam = cam;
		}
	}
	if (camOut) *camOut = bestCam;
	return best;
}

// Record that a bias pick drew `guid` toward camera `camId` (a pick that earned a bonus:
// 0 <= dist <= proxMidTiles). Real players and non-bonus picks are not counted.
inline void proxCamCharge(uint32_t camId, uint32_t guid, int32_t dist, int32_t midTiles) {
	if (camId == 0 || dist < 0 || dist > midTiles || !s_proxCamCapOn) return;
	const int64_t now = OTSYS_TIME();
	auto& b = s_proxCamBudget[camId];
	if (b.windowStartMs == 0 || now - b.windowStartMs >= s_proxCamWindowMs) {
		b.windowStartMs = now;
		b.bots.clear();
		b.fullLogged = false;
	}
	if (!b.bots.insert(guid).second) return;
	s_proxCamCharged60s++;
	if (!b.fullLogged && static_cast<int32_t>(b.bots.size()) >= s_proxCamCap) {
		b.fullLogged = true;
		const auto cp = g_game().getPlayerByID(camId);
		botlog::debug("[PROXCAM] full cam='{}' id={} bots={} cap={} window={}s (bias off for new bots until the window ends)",
			cp ? cp->getName() : std::string("?"), camId, b.bots.size(), s_proxCamCap, s_proxCamWindowMs / 1000);
	}
}

inline std::unordered_map<uint32_t, std::pair<size_t, int64_t>> s_leavingWpTimer; // guid → {waypointIdx, startTime}

inline std::unordered_map<uint32_t, int64_t> s_leavingPhaseStart;                // guid → phase start time
// #413: the LEAVING clocks pause while the bot fights its way out. doHuntLeaving stamps lastFightMs on a
// tick it holds the walk for a hunt target, and the next tick credits the gap (capped at 2 s, so a
// hibernation gap is never credited) to s_leavingPhaseStart and to the per-row stuck clock. creditedMs is
// capped at the phase budget, so a bot that never stops fighting still times out at 2x the budget.
struct LeavingCombatClock {
	int64_t lastFightMs = 0;    // last tick held for a target (0 = not fighting)
	int64_t episodeStartMs = 0; // this fight's first tick, for the [LEAVING_COMBAT] line
	int64_t creditedMs = 0;     // total credited this LEAVING phase
	uint32_t episodes = 0;
};
inline std::unordered_map<uint32_t, LeavingCombatClock> s_leavingCombat;
inline constexpr int64_t LEAVING_COMBAT_TICK_GAP_MAX_MS = 2000;

inline std::unordered_map<uint32_t, int64_t> s_huntTravelStart;                  // guid → TRAVEL_TO phase start time

// #97 abort-loop breaker: consecutive hunt aborts from (about) the same tile, per bot.
// Reset by a completed hunt (finishResupplyAndReroll / virtual resupply done) or by an
// abort somewhere else. HUNT_ABORT_LOOP_LIMIT-th abort in a row -> town reset + [ABORTLOOP].
struct BotHuntAbortLoop {
	Position pos;
	uint32_t count = 0;
};
inline std::unordered_map<uint32_t, BotHuntAbortLoop> s_huntAbortLoop; // guid -> last abort tile + streak
inline constexpr uint32_t HUNT_ABORT_LOOP_LIMIT = 5;
inline constexpr int32_t HUNT_ABORT_LOOP_RADIUS = 2; // "same tile", tolerant of a 1-2 tile drift

// Every activate/wake path seeds tickCounter with a per-bot phase instead of 0, so bots that
// activate or wake in the same batch don't share tick phase and collide on the same %TICK_FREQ_*
// dispatcher windows forever. 30 = lcm(2,3,5,10) covers all TICK_FREQ_* cadences; *7 decorrelates
// sequential guids (guids are near-sequential in the DB). See BOT_NAV_REALISM_PLAN.md Phase 1.
inline constexpr uint32_t BOT_TICK_PHASE_LCM = 30;

inline uint32_t botInitialTickPhase(uint32_t guid) {
	return (guid * 7u) % BOT_TICK_PHASE_LCM;
}

inline std::unordered_map<uint32_t, uint32_t> s_partyLeaderId;       // guid → leader creature ID

// #91/#92: a standing order a player gave a human-led party member by verb (bot_verb.cpp).
// FOLLOW is the default party behaviour (no entry needed). STAY holds the tile and fights only
// what it can reach without walking. FLEE disengages and sticks to the leader until fleeUntilMs
// (`come` is a short FLEE). HUNT widens the target pick to any monster near the leader.
// attackTargetId (any mode but FLEE) is a forced target; healTargetId gives a druid's exura sio
// to one player until healUntilMs. Erased in exitPartyMode, so it never outlives the party.
enum class PartyOrderMode : uint8_t { FOLLOW = 0, STAY = 1, FLEE = 2, HUNT = 3 };
struct PartyOrder {
	PartyOrderMode mode = PartyOrderMode::FOLLOW;
	Position stayPos;
	uint32_t attackTargetId = 0;
	uint32_t healTargetId = 0;
	int64_t healUntilMs = 0;
	int64_t fleeUntilMs = 0;
	uint32_t issuerId = 0;
	int64_t lastApplyLogMs = 0;
};
inline std::unordered_map<uint32_t, PartyOrder> s_partyOrder;          // guid → order
inline const char* partyOrderModeName(PartyOrderMode m) {
	switch (m) {
		case PartyOrderMode::STAY: return "stay";
		case PartyOrderMode::FLEE: return "flee";
		case PartyOrderMode::HUNT: return "hunt";
		default: return "follow";
	}
}
// Per-speaker verb rate limit (creature id → recent command times).
struct VerbRate {
	std::vector<int64_t> times;
	int64_t lastListMs = 0;
	int64_t warnedUntilMs = 0;
};
inline std::unordered_map<uint32_t, VerbRate> s_verbRate;

// BOT_PARTY_INVITE_RENDEZVOUS: PARTY_MAX_BOTS (was 4) is GONE. A player may conscript as many
// bots as they ask for — some quests need a full team. Human-led members are also exempt from
// botPartyMaxPct by construction (that cap's numerator is s_botToPartyHunt, which human-led
// parties never populate); see the comment at partyCapAllows.

// Party hunt session tracking
inline std::unordered_map<uint32_t, std::vector<uint32_t>> s_partyHuntMembers;   // partyHuntId → member guids

inline std::unordered_map<uint32_t, uint32_t> s_partyHuntScript;                  // partyHuntId → huntScriptId

inline std::unordered_map<uint32_t, uint32_t> s_partyHuntLeaderGuid;              // partyHuntId → EK leader guid

inline std::unordered_map<uint32_t, uint32_t> s_partyHuntDeathCount;              // partyHuntId → total deaths

inline std::unordered_map<uint32_t, uint32_t> s_partyHuntKillCount;               // partyHuntId → total kills

// #193 team return. When the leader's hunt ends (LEAVING / RESUPPLYING, or an abort that walks or
// teleports home) the party is NOT dissolved: the leader leads the whole team back to the depot,
// members keep following it as a party, and the team disbands only at the depot (leader's
// resupply reaches its post-depot reroll), after every awake member has arrived or the straggler
// wait has run out. One record per partyHuntId; erased by dissolvePartyHunt /
// dissolveVirtualPartyHunt (every dissolve path, so a record can never outlive its party).
// Telemetry: [PARTY_RETURN] start | member_arrived | disband.
struct PartyReturnRec {
	int64_t startMs = 0;
	int64_t depotMs = 0;    // first tick the leader was at the depot (resupply prepareStep >= 1)
	uint32_t leaderGuid = 0;
	std::unordered_set<uint32_t> arrived;
};
inline std::unordered_map<uint32_t /*partyHuntId*/, PartyReturnRec> s_partyReturn;
// #240: guid -> (hunt script id, huntStartTime) already redirected to its town once
// (redirectHuntToScriptTown): one shot per hunt, so a town mismatch that travel cannot fix (a
// script town whose boat lands elsewhere) never loops travel -> prepare -> travel.
inline std::unordered_map<uint32_t, std::pair<uint32_t, int64_t>> s_huntTownRedirect;
// #263: an awake support whose virtual party's leader is hibernated used to leave the party on its
// first live tick (doPartyHunt: no leader Player -> exitPartyHuntMode). It now co-wakes the leader
// (wakeBot cascade -> the rest of the team + materializeCanaryParty) and holds in the party while
// that is pending. guid -> when the hold started / when the next co-wake may be tried.
struct PartyLeaderHibHold {
	int64_t sinceMs = 0;
	int64_t nextTryMs = 0;
	uint32_t tries = 0;
};
inline std::unordered_map<uint32_t, PartyLeaderHibHold> s_partyLeaderHibHold;
inline constexpr int64_t PARTY_LEADER_COWAKE_RETRY_MS = 3000;
// A co-wake refused for this long (strict test scope, data poison, debug isolation) gives up and
// the support leaves with reason=leader_hibernated -- the counted residual.
inline constexpr int64_t PARTY_LEADER_HIB_HOLD_MS = 30000;
// #263 telemetry, summarised every 5 min by [PARTY_EXIT_SUM]: support exits by reason, and the
// co-wakes that kept a support in its party.
inline std::unordered_map<std::string, uint32_t> s_partyExitByReason;
inline uint32_t s_partyCowakeOk = 0;
inline uint32_t s_partyCowakeRefused = 0;
inline uint32_t s_partyVirtAwakeSkipped = 0; // awake candidates a virtual formation passed over
inline int64_t s_partyExitSumLastMs = 0;
// #264: solo virtual hunt starts (virtualTryStartHunt) by where they prepare. travel = a
// cross-town script, journey first (twin of tryStartHunt); noboat = cross-town but a town at
// either end has no boat/carpet, so it prepares in place as before; local = the script's town.
inline uint32_t s_vsoloStartLocal = 0;
inline uint32_t s_vsoloStartTravel = 0;
inline uint32_t s_vsoloStartNoBoat = 0;
// A member within this many tiles of the leader (same floor) while the leader is at the depot
// counts as arrived. Depot halls are ~10-14 tiles across; 7 = "in the same depot room".
inline constexpr int32_t PARTY_RETURN_ARRIVE_DIST = 7;
// How long the leader holds its post-depot reroll for awake members that have not arrived yet.
// The followers' own separation teleport fires after 1.5s, so a live straggler normally closes
// the gap well inside this; it exists for a member that is dead/temple-chilling or truly stuck.
inline constexpr int64_t PARTY_RETURN_STRAGGLER_WAIT_MS = 60000;

struct NavEvent {
	std::string eventType;
	uint32_t huntScriptId = 0;
	std::string huntScriptName;
	int32_t routeTownId = 0;
	std::string routeType;
	std::string townName;
	std::string botName;
	std::string context;
};

inline std::vector<NavEvent> s_pendingNavEvents;

inline void trackNavEvent(const std::string& eventType,
                          const BotState& bot,
                          uint32_t huntScriptId = 0,
                          const std::string& huntScriptName = "",
                          int32_t routeTownId = 0,
                          const std::string& routeType = "",
                          const std::string& context = "") {
	auto player = bot.getPlayer();
	std::string botName = player ? player->getName() : "unknown";
	std::string townName = bot.townName;
	int32_t effectiveTownId = routeTownId > 0 ? routeTownId : static_cast<int32_t>(bot.townId);
	s_pendingNavEvents.push_back({eventType, huntScriptId, huntScriptName,
	                              effectiveTownId, routeType, townName, botName, context});
}

inline std::string getHuntScriptName(const BotState& bot, const std::vector<HuntScript>& scripts) {
	for (const auto& s : scripts) {
		if (s.id == bot.huntScriptId) return s.name;
	}
	return "";
}

// "13 (Darashia)", for the answers of /cavebot
inline std::string townLabel(uint32_t townId) {
	const auto town = g_game().map.towns.getTown(townId);
	return fmt::format("{} ({})", townId, town ? town->getName() : "?");
}

inline const char* waypointTypeName(WaypointType t) {
	switch (t) {
		case WaypointType::NODE: return "node";
		case WaypointType::STAND: return "stand";
		case WaypointType::LADDER: return "ladder";
		case WaypointType::ROPE: return "rope";
		case WaypointType::HOLE: return "hole";
		case WaypointType::STAIRS_UP: return "stairs_up";
		case WaypointType::STAIRS_DOWN: return "stairs_down";
		case WaypointType::DOOR: return "door";
		case WaypointType::ACTION: return "action";
		case WaypointType::LEVITATE_UP: return "levitate_up";
		case WaypointType::LEVITATE_DOWN: return "levitate_down";
		case WaypointType::MACHETE: return "machete";
		case WaypointType::USE_WITH: return "use_with";
		case WaypointType::NPC_INTERACT: return "npc_interact";
		case WaypointType::TELEPORT: return "teleport";
		default: return "unknown";
	}
}

// #368 item 3 / #377 item 6: movable blocking items (a movable statue, a crate). A bot's path query runs
// with FLAG_IGNOREBLOCKITEM (map.cpp getPathfindingTile, "bot players push items like strong monsters"), so
// A*, the zgraph and the navdump all treat a MOVABLE solid item as floor, while the walk step refuses it.
// pushMovableBlocker (bot_liveness.cpp) is the push half: before the step it drags the item to a free
// neighbour tile through Game::playerMoveItem, as a player would. When no push is possible (no free tile,
// a house, a script refuses the move) the cell goes into this set: the live A* adapters below read it as a
// wall until it expires, so the next re-plan routes round it. Shared by bot_liveness.cpp (writer),
// bot_nav.cpp / bot_combat.cpp (adapters) and bot_tick.cpp (summary): `inline`, one instance.
struct MoveBlockerAvoid {
	int64_t sinceMs = 0;
	int64_t untilMs = 0;
	uint16_t itemId = 0;
};
inline constexpr int64_t MOVE_BLOCKER_AVOID_MS = 120000;
inline std::unordered_map<uint64_t, MoveBlockerAvoid> s_moveBlockerAvoid;
// Per 5-min window, logged as "[MOVE_BLOCKER] summary" next to the [OBSTACLE] summary.
inline uint32_t s_moveBlocker5mPush = 0;
inline uint32_t s_moveBlocker5mRoute = 0;
inline uint32_t s_moveBlocker5mFail = 0;
inline uint32_t s_moveBlocker5mLogged = 0; // per-event lines this window (cap MOVE_BLOCKER_LOG_CAP)
inline constexpr uint32_t MOVE_BLOCKER_LOG_CAP = 30;

// #31 creature push: a bot drags a PUSHABLE monster (monster.lua `pushable = true`, e.g. the Cake
// Golem) off the tile it needs, as a player would, through Game::playerMoveCreatureByID (the client's
// drag path: adjacency, isPushable, throw range, BLOCKPATH, PZ, occupied tile, onMoveCreature events).
// Never a player, an NPC or a player's summon. pushBlockingCreature (bot_liveness.cpp) issues the drag;
// the move runs as a dispatcher walk event, so resolveCreaturePush reads the result back from the map
// on a later tick ([CREATURE_PUSH] ... result=ok|fail). Per 5 min: "[CREATURE_PUSH] summary".
enum class CreaturePush : uint8_t {
	NONE, // no single pushable monster on the tile (or not adjacent)
	ISSUED, // the drag was sent
	WAIT, // cooldown, exhaust or the previous push not read back yet
	NO_TILE, // no free tile next to the monster to put it on
};
struct CreaturePushPending {
	uint32_t monsterId = 0;
	Position from {}, to {};
	int64_t issuedMs = 0;
	const char* why = "";
};
inline constexpr int64_t CREATURE_PUSH_COOLDOWN_MS = 1500;
inline constexpr int64_t CREATURE_PUSH_RESOLVE_MS = 1500;
inline constexpr uint32_t CREATURE_PUSH_LOG_CAP = 80;
inline std::unordered_map<uint32_t, CreaturePushPending> s_creaturePushPending; // bot guid -> push in flight
inline std::unordered_map<uint32_t, int64_t> s_creaturePushLastMs; // bot guid -> last push issued
inline uint32_t s_creaturePush5mIssued = 0;
inline uint32_t s_creaturePush5mOk = 0;
inline uint32_t s_creaturePush5mFail = 0;
inline uint32_t s_creaturePush5mNoTile = 0;
inline uint32_t s_creaturePush5mLure = 0;
inline uint32_t s_creaturePush5mLogged = 0;

inline uint64_t moveBlockerKey(const Position& p) {
	return (static_cast<uint64_t>(p.x) << 24) | (static_cast<uint64_t>(p.y) << 8) | static_cast<uint64_t>(p.z);
}
// The avoid entry for `p`, or nullptr. An expired entry is dropped here. O(1) and allocation-free
// when nothing is avoided (the usual case): every live A* node pays one empty() test.
inline const MoveBlockerAvoid* moveBlockerAvoidAt(const Position& p) {
	if (s_moveBlockerAvoid.empty()) {
		return nullptr;
	}
	const auto it = s_moveBlockerAvoid.find(moveBlockerKey(p));
	if (it == s_moveBlockerAvoid.end()) {
		return nullptr;
	}
	if (OTSYS_TIME() >= it->second.untilMs) {
		s_moveBlockerAvoid.erase(it);
		return nullptr;
	}
	return &it->second;
}
// A cell the planner must route round: avoided AND still solid (a cell whose item someone moved away
// since is floor again at once, without waiting for the expiry).
inline bool moveBlockerWall(const Position& p, const std::shared_ptr<Tile>& tile) {
	return moveBlockerAvoidAt(p) != nullptr && tile && tile->hasFlag(TILESTATE_BLOCKSOLID);
}

enum class MoveBlockerPush : uint8_t {
	NONE, // no movable solid item on the tile (or an immovable one too: pushing would not open it)
	PUSHED, // every movable solid item was dragged off the tile
	WAIT, // the bot is exhausted (canDoAction false): try on the next tick
	ROUTE, // no push possible: the cell is avoided by the planner for MOVE_BLOCKER_AVOID_MS
	AVOIDED, // the cell is already avoided: leave the step to the walk-desync re-plan
};

// Server-side Provider for botnav::findPath.
struct BotTileQueryAdapter {
	std::shared_ptr<Creature> creature;
	uint32_t navSeed = 0;
	int32_t jitterMask = 0;
	// #198: when noise.scale > 1 the jitter is botnav::shapeNoise (smooth habit + per-walk field),
	// the same function the offline botnavsim provider calls.
	botnav::NoiseParams noise {};

	// canWalkTo returns nullptr for blocked/FC tiles (except the botAllowFcPos
	// whitelisted destination), so FC-avoidance is inherited here for free.
	int32_t tileWalkCost(const Position& pos) const {
		const auto& tile = g_game().map.canWalkTo(creature, pos);
		if (!tile || moveBlockerWall(pos, tile)) { // #368: an unpushable movable item is a wall for a while
			return -1;
		}
		return static_cast<int32_t>(AStarNodes::getTileWalkCost(creature, tile));
	}

	// #198: statically blocked 8-neighbours (no tile, no ground, or a blocker), stairs and
	// teleports excepted. Creatures do not count: the wall cost is about the map, not the crowd.
	// Only called by the kernel when PathParams::wallCost > 0 (a watched bot's wall-offset walk).
	// #210: IMMOVABLE solid blockers only -- exactly what a bot cannot walk through. A bot's path
	// query (Tile::queryAdd with FLAG_IGNOREBLOCKITEM) ignores every BLOCKPATH item and every
	// MOVEABLE solid item, so the navdump (and botnavsim, and movement_metrics) records those tiles
	// as open floor. Counting all BLOCKSOLID here made the live kernel steer around crates and
	// furniture that the offline proof and the metric both treat as floor.
	static bool staticBlocked(const Position& n) {
		const auto& tile = g_game().map.getTile(n);
		if (!tile || !tile->getGround()) {
			return true;
		}
		return tile->hasFlag(TILESTATE_IMMOVABLEBLOCKSOLID)
			&& !tile->hasFlag(TILESTATE_FLOORCHANGE) && !tile->hasFlag(TILESTATE_TELEPORT);
	}
	// #198: the same static test for one tile (the kernel's inside-corner cost).
	bool blockedAt(const Position& pos) const {
		return staticBlocked(pos);
	}
	int32_t blockedNeighbors(const Position& pos) const {
		int32_t c = 0;
		for (int32_t dx = -1; dx <= 1; dx++) {
			for (int32_t dy = -1; dy <= 1; dy++) {
				if (dx == 0 && dy == 0) {
					continue;
				}
				if (staticBlocked(Position(static_cast<uint16_t>(pos.x + dx), static_cast<uint16_t>(pos.y + dy), pos.z))) {
					c++;
				}
			}
		}
		return c;
	}

	// Deterministic per-bot per-tile noise in [0, jitterMask]. xor-mul-shift hash.
	int32_t jitter(const Position& pos) const {
		if (jitterMask == 0) {
			return 0;
		}
		if (noise.scale > 1 && noise.amp > 0) {
			return botnav::shapeNoise(noise, pos.x, pos.y);
		}
		uint32_t h = navSeed
			^ (static_cast<uint32_t>(pos.x) * 0x9E3779B1u)
			^ (static_cast<uint32_t>(pos.y) * 0x85EBCA77u);
		h ^= h >> 15;
		h *= 0x2C1B3C6Du;
		h ^= h >> 12;
		return static_cast<int32_t>(h & static_cast<uint32_t>(jitterMask));
	}

	bool sightClear(const Position& from, const Position& to) const {
		return g_game().map.isSightClear(from, to, true);
	}
};

// Engine-owned reusable node pool (single-threaded dispatcher → one is enough).
inline botnav::PathNodePool s_botPathPool(botnav::PC_DEFAULT_MAX_NODES);

// #166: a magic wall / wild growth is a TEMPORARY blocker (it decays in ~20 s). The blocker probe
// treats it as walkable on its second pass, which is how "walled in" is told apart from "no way".
inline bool tileHasTempWall(const std::shared_ptr<Tile>& tile) {
	if (!tile) {
		return false;
	}
	const auto items = tile->getItemList();
	if (!items) {
		return false;
	}
	for (const auto& it : *items) {
		if (!it) {
			continue;
		}
		const uint16_t id = it->getID();
		if (id == ITEM_MAGICWALL || id == ITEM_MAGICWALL_PERSISTENT || id == ITEM_MAGICWALL_SAFE
		    || id == ITEM_WILDGROWTH || id == ITEM_WILDGROWTH_PERSISTENT || id == ITEM_WILDGROWTH_SAFE) {
			return true;
		}
	}
	return false;
}

// Does the server let this bot through `other` (Player::wouldWalkthrough: Expert PvP pass-through unless in a
// PvP situation or a red-fist tank, PZ / no-PvP tiles, protection level, Optional PvP, same-party bots)? Read-only.
// Every engine "who is in the way" question asks this, so a creature the bot may step through is never a blocker.
inline bool botPassesThrough(const std::shared_ptr<Creature>& self, const std::shared_ptr<Creature>& other) {
	const auto me = self ? self->getPlayer() : nullptr;
	if (!me || !other || other == self) {
		return true;
	}
	return me->wouldWalkthrough(other);
}

// #166: the bot's ordinary tile query with every creature taken out of it. A* over this answers
// "is there a way if nobody stood in it?" — the path it returns is then walked to find the FIRST
// creature in the way. Same flags as getPathfindingTile (map.cpp) plus FLAG_IGNOREBLOCKCREATURE, so
// the walls, doors, PZ-lock rules and the FC whitelist are exactly the bot's own.
struct BotBlindQueryAdapter : BotTileQueryAdapter {
	bool tempWallPassable = false; // second pass: a magic wall / wild growth counts as floor
	// #267 detour guard: only BOT bodies are taken out; a human, a monster or an NPC stays a wall. So
	// the path answers "how far if the bots in the way let us by?" -- a Thais alley detour was half an
	// NPC in the other alley, and the all-creature probe named the NPC and let the 94-step walk go.
	bool botsOnly = false;
	int32_t tileWalkCost(const Position& pos) const {
		const auto& tile = g_game().map.getTile(pos);
		if (!tile || !tile->getGround() || moveBlockerWall(pos, tile)) { // #368: as BotTileQueryAdapter
			return -1;
		}
		if (creature->getTile() != tile) {
			// House furniture is a wall to a bot (Map::canWalkTo's rule; nobody pushes it out of a house).
			if (tile->getHouse() && tile->hasFlag(TILESTATE_BLOCKSOLID)) {
				return -1;
			}
			const uint32_t flags = FLAG_PATHFINDING | FLAG_IGNOREFIELDDAMAGE | FLAG_IGNOREBLOCKITEM | FLAG_IGNOREBLOCKCREATURE;
			if (tile->queryAdd(0, creature, 1, flags) != RETURNVALUE_NOERROR) {
				if (!tempWallPassable || !tileHasTempWall(tile) || tile->hasFlag(TILESTATE_FLOORCHANGE)) {
					return -1;
				}
			}
			if (botsOnly) {
				if (const auto cs = tile->getCreatures()) {
					for (const auto& c : *cs) {
						if (!c || c == creature || c->isInGhostMode()) {
							continue;
						}
						const auto pl = c->getPlayer();
						// A creature the server lets us through is no wall either (the ordinary search walks it)
						if ((!pl || !pl->isBotPlayer()) && !botPassesThrough(creature, c)) {
							return -1;
						}
					}
				}
			}
		}
		return static_cast<int32_t>(AStarNodes::getTileWalkCost(creature, tile));
	}
};

// #166: what stands between a bot and where it wants to go, after an ordinary search failed.
struct BotBlockProbe {
	enum class Kind : uint8_t {
		NONE,        // not probed
		CLEAR,       // the creature-blind path has nobody on it (the miss was something else)
		CREATURE,    // the first creature on the creature-blind path is the blocker
		WALLED,      // no way unless a magic wall / wild growth goes away
		UNREACHABLE, // no way at all from here (within the search budget)
	};
	Kind kind = Kind::NONE;
	uint32_t blockerId = 0;   // creature id
	uint32_t blockerGuid = 0; // players only
	bool blockerIsBot = false;
	bool blockerIsHuman = false;
	bool blockerIsMonster = false;
	int32_t blockIdx = -1;    // index of the blocker's tile on `path`
	int32_t pathLen = -1;     // #267: full length of the creature-blind path (before truncation)
	Position blockerPos;
	int32_t passedThrough = 0; // creatures on the path before the blocker that the bot may step through
	std::vector<Position> path; // creature-blind path, start-exclusive (truncated)
	static const char* kindName(Kind k) {
		switch (k) {
			case Kind::CLEAR: return "clear";
			case Kind::CREATURE: return "creature";
			case Kind::WALLED: return "walled";
			case Kind::UNREACHABLE: return "unreachable";
			default: return "none";
		}
	}
};

// #166 telemetry state. [BOT_BLOCKED] / [GANG_STALL] / [GANG_LEAVE].
struct BotBlockCache { int64_t atMs = 0; Position target; Position from; bool botsOnly = false; BotBlockProbe probe; }; // #267: + from, botsOnly
inline std::unordered_map<uint32_t, BotBlockCache> s_blockProbeCache; // guid -> last probe (rate limit)
inline std::unordered_map<uint32_t, int64_t> s_blockLogNext;          // guid -> next [BOT_BLOCKED] line
inline std::unordered_map<uint32_t, int32_t> s_blockGiveupStreak;     // guid -> consecutive bot-blocked give-ups
inline uint32_t s_block60sEvents = 0, s_block60sWalled = 0, s_block60sGiveups = 0, s_block60sProbes = 0;
inline std::unordered_set<uint32_t> s_block60sBots;
// walk-through + crowd telemetry ([WALKTHROUGH] / [CROWD] 60s lines; cumulative totals for before/after compares).
inline uint32_t s_wt60sSteps = 0, s_wt60sProbeSkips = 0, s_wt60sLogs = 0;
inline std::unordered_set<uint32_t> s_wt60sBots;
inline std::map<std::string, uint32_t> s_wt60sBy; // rule -> steps
inline uint64_t s_wtTotalSteps = 0;
inline uint32_t s_crowd60sWaits = 0, s_crowd60sClear = 0, s_crowd60sTimeout = 0, s_crowd60sRepick = 0, s_crowd60sGiveUnreach = 0,
                s_crowd60sGiveBlocked = 0, s_crowd60sWaitMsMax = 0, s_crowd60sYield = 0;
inline uint64_t s_crowd60sWaitMsSum = 0;
inline uint64_t s_crowdTotWaits = 0, s_crowdTotClear = 0, s_crowdTotTimeout = 0, s_crowdTotRepick = 0, s_crowdTotGiveUnreach = 0,
                s_crowdTotGiveBlocked = 0;
// Crowd push ([CROWD] push lines, the push part of [CROWD] 60s): rolls once per blocker (botCrowdPushChancePct),
// drags issued / landed / refused by the server, refused before the drag (no tile, a real player's cap, the target's
// cooldown, not pushable), and the pushes of a real (human) player.
inline uint32_t s_crowd60sRollHit = 0, s_crowd60sRollMiss = 0, s_crowd60sPush = 0, s_crowd60sPushOk = 0, s_crowd60sPushFail = 0,
                s_crowd60sPushNoTile = 0, s_crowd60sPushCap = 0, s_crowd60sPushCool = 0, s_crowd60sPushNotPushable = 0, s_crowd60sPushReal = 0;
inline uint64_t s_crowdTotRollHit = 0, s_crowdTotRollMiss = 0, s_crowdTotPush = 0, s_crowdTotPushOk = 0, s_crowdTotPushFail = 0, s_crowdTotPushReal = 0;
// NPC blockers (botCrowdPushNpcs on): NPCs met as a blocker, refused before any walk-up because not pushable, a drag
// held back because somebody talks to the NPC, drags issued at an NPC, and those that landed.
inline uint32_t s_crowd60sNpc = 0, s_crowd60sNpcNotPushable = 0, s_crowd60sNpcTalk = 0, s_crowd60sNpcPush = 0, s_crowd60sNpcPushOk = 0;
inline uint64_t s_crowdTotNpc = 0, s_crowdTotNpcPush = 0, s_crowdTotNpcPushOk = 0;
inline uint32_t s_yield60sAsked = 0, s_yield60sMoved = 0, s_yield60sNoTile = 0, s_yield60sWaits = 0;
// #490: a party-hunt FOLLOWER (state PARTY, not the leader) standing still gives way like an idle bot.
// Before, PARTY was never moved: three awake parties queueing for the Rotten Blood shovel hole in the
// 1-wide Darashia alley (33077..33078,32438,7) held an outbound bot head-on for ~50 s.
// `botyield party on|off` (default on, resets on engine load). 60s line: party= (followers moved),
// partyFixed= (a follower asked while the switch is off, or a party leader in PARTY state).
inline bool s_botYieldParty = true;
inline uint32_t s_yield60sParty = 0, s_yield60sPartyFixed = 0;

// #490: a recovery route is a LEAVING route of the hunt the bot was on. A bot drafted into a party hunt
// (leader or support, live or virtual) starts a new hunt, so a recovery route left over from an abort
// (the admin `partyhunt` used abortHunt, which picks one) would replace the party hunt's travel_from at
// its LEAVING. Logs only when something was actually stale: [PARTY_RECOVERY_CLEAR] (expected ~0/h).
inline void botClearStaleRecovery(BotState& b, const char* site) {
	if (!b.isRecoveryRoute && b.recoveryWaypoints.empty()) {
		return;
	}
	botlog::debug("[PARTY_RECOVERY_CLEAR] bot='{}' site={} flag={} wps={}", b.name, site, b.isRecoveryRoute ? 1 : 0,
		b.recoveryWaypoints.size());
	b.recoveryWaypoints.clear();
	b.isRecoveryRoute = false;
}
// #267 detour guard: a FOUND path that walks round a bot standing in the way (holdBotDetour).
// `botyield detour on|off` (default on, resets on engine load): off = measure + log only, never hold.
inline bool s_botDetourHold = true;
inline uint32_t s_detour60sChecks = 0, s_detour60sProbes = 0, s_detour60sBot = 0, s_detour60sHeld = 0;
inline uint32_t s_detour60sTaken = 0, s_detour60sTaken30 = 0, s_detour60sMaxExtra = 0;
inline std::unordered_map<uint32_t, int64_t> s_detourLogNext; // guid -> next per-bot [BOT_DETOUR] line
inline std::unordered_map<uint32_t, int64_t> s_detourMutualSince; // guid -> waiting for a head-on walker to ask us aside
inline uint32_t s_detour60sMutual = 0;
inline constexpr int64_t DETOUR_MUTUAL_WAIT_MS = 2500;
inline int64_t s_blockProbeTickStamp = 0;
inline uint32_t s_blockProbesThisTick = 0;
struct GangLeaveTrack { Position exitPos; int64_t exitMs = 0; int64_t lastSeenMs = 0; uint32_t blocked = 0; int64_t taskMs = 0; };
inline std::unordered_map<uint32_t, GangLeaveTrack> s_gangLeave;     // ex-raid member guid -> leave clock
inline std::unordered_map<uint32_t, int64_t> s_gangStallSince;       // raid member guid -> cannot-hit since
inline std::unordered_map<uint32_t, int64_t> s_gangStallLogNext;     // raid member guid -> next [GANG_STALL]
inline const char* s_pkExitWhy = nullptr;                             // set by doPKAttack exit sites
// #256: a raid member standing in a protection zone cannot attack (Canary blocks it).
inline std::unordered_map<uint32_t, int64_t> s_gangPzSince;      // raid member guid -> stuck in a PZ since
inline std::unordered_map<uint32_t, int64_t> s_gangApproachNext; // raid member guid -> next approach search (after a miss)
inline std::unordered_map<uint32_t, int64_t> s_gangPzLogNext;    // raid member guid -> next [GANG_PZ] line
inline constexpr int64_t GANG_PZ_LEAVE_MS = 10000;     // in a PZ this long without getting out: leaves with reason=pz
inline constexpr int64_t GANG_APPROACH_RETRY_MS = 700; // after a failed approach search
inline bool botTileInPz(const Position& p) {
	const auto t = g_game().map.getTile(p);
	return t && t->hasFlag(TILESTATE_PROTECTIONZONE);
}

// #166 fix: bot-to-bot yield. Runtime toggle (`/cavebot botyield on|off`, default on) so the same
// binary runs both arms of the A/B; it is a debug switch, not a tunable, hence not in config.lua.
inline bool s_botYieldEnabled = true;
inline std::unordered_map<uint32_t, int64_t> s_yieldHoldUntil;    // blocker guid -> own AI paused while it steps aside
inline std::unordered_map<uint32_t, int64_t> s_yieldWaitUntil;    // requester guid -> waiting for the way to clear
inline std::unordered_map<uint32_t, int64_t> s_yieldBlockedSince; // requester guid -> start of this bot-blocked episode
inline std::unordered_map<uint32_t, int64_t> s_yieldAskedNext;    // blocker guid -> may be asked again (anti ping-pong)
enum class BotYieldResult : uint8_t { NONE, WAIT, QUEUED, MOVED };
inline constexpr int64_t BOT_YIELD_EPISODE_MS = 20000;  // bot-blocked waiting budget per walk
inline constexpr int64_t GANG_STALL_LEAVE_MS = 25000;   // a raid member that cannot hit for this long drops out
inline bool yieldWaiting(uint32_t guid, int64_t now) {
	auto it = s_yieldWaitUntil.find(guid);
	return it != s_yieldWaitUntil.end() && now < it->second;
}

// Convert a forward tile path (start-exclusive) into the Direction list order
// that Player::startAutoWalk consumes (reverse of forward step order).
inline void botPathToDirs(const Position& startPos, const std::vector<Position>& path, std::vector<Direction>& outDirs) {
	outDirs.clear();
	Position prev = startPos;
	for (const auto& p : path) {
		const int dx = static_cast<int>(p.x) - static_cast<int>(prev.x);
		const int dy = static_cast<int>(p.y) - static_cast<int>(prev.y);
		Direction d = DIRECTION_NONE;
		if (dx == 1 && dy == 0) d = DIRECTION_EAST;
		else if (dx == -1 && dy == 0) d = DIRECTION_WEST;
		else if (dx == 0 && dy == 1) d = DIRECTION_SOUTH;
		else if (dx == 0 && dy == -1) d = DIRECTION_NORTH;
		else if (dx == 1 && dy == -1) d = DIRECTION_NORTHEAST;
		else if (dx == 1 && dy == 1) d = DIRECTION_SOUTHEAST;
		else if (dx == -1 && dy == -1) d = DIRECTION_NORTHWEST;
		else if (dx == -1 && dy == 1) d = DIRECTION_SOUTHWEST;
		if (d != DIRECTION_NONE) outDirs.push_back(d);
		prev = p;
	}
	std::reverse(outDirs.begin(), outDirs.end());
}

// #198: the path shape of one walk of a WATCHED bot (bot_movement.cpp, botMoveShapeFor): the kernel
// cost terms (turn cost, heuristic, diagonal and wall costs) plus the smooth noise. Null = the
// pre-#198 kernel (white jitter, stock costs) -- every unwatched bot and every non-goTo caller.
struct BotPathShape {
	botnav::PathParams cost {}; // only the #198 fields are read
	botnav::NoiseParams noise {};
};

// Run the pathcore kernel with per-bot jitter against live tiles. Fills dirList
// in startAutoWalk order. Returns true on success. Mirrors the server fpp.
// `pool` = the node budget: the 512-node engine pool by default; #210's planner direct search
// passes its own 4096-node pool (the stock planner's BotAStarNodes budget).
inline bool botJitterPath(const std::shared_ptr<Player>& player, const Position& startPos, const Position& target, const FindPathParams& fpp, uint32_t navSeed, int32_t jitterMask, std::vector<Direction>& dirList, const BotPathShape* shape = nullptr, botnav::PathNodePool* pool = nullptr) {
	BotTileQueryAdapter adapter { player, navSeed, jitterMask };
	botnav::PathParams pp;
	if (shape) {
		adapter.noise = shape->noise;
		adapter.noise.habitSeed = navSeed;
		adapter.jitterMask = shape->noise.amp;
		pp.turnCost45 = shape->cost.turnCost45;
		pp.turnCost90 = shape->cost.turnCost90;
		pp.diagonalCost = shape->cost.diagonalCost;
		pp.wallCost = shape->cost.wallCost;
		pp.wallCostCap = shape->cost.wallCostCap;
		pp.heuristicPct = shape->cost.heuristicPct;
		pp.cornerCost = shape->cost.cornerCost;
	}
	pp.fullPathSearch = fpp.fullPathSearch;
	pp.allowDiagonal = fpp.allowDiagonal;
	pp.keepDistance = fpp.keepDistance;
	pp.clearSight = fpp.clearSight;
	pp.maxSearchDist = fpp.maxSearchDist;
	pp.minTargetDist = fpp.minTargetDist;
	pp.maxTargetDist = fpp.maxTargetDist;
	std::vector<Position> posPath;
	{
		BotCostScope costScope(BCB_PATH); // #395
		if (!botnav::findPath(startPos, target, posPath, pp, adapter, pool ? *pool : s_botPathPool)) {
			return false;
		}
	}
	botPathToDirs(startPos, posPath, dirList);
	return !dirList.empty();
}

// The base vocations a bot can have. The engine's base vocation is derived from the
// VOCATION ID (botBaseVocOf below), never from the server's Vocation::getBaseId(): the vocation
// ids are the same on both cores (monk 9, exalted monk 10), the server base ids are not (Crystal
// gives both monks baseid 5, Canary 9). The monk's engine key is 9, the unpromoted monk's
// vocation id, which equipment.csv, generate.py and bot_pool.lua also key on. Per-voc tables are
// sized BOT_VOC_SLOTS and indexed by base vocation; iterate kBotBaseVocs, never 1..4.
inline constexpr uint8_t BOT_BASE_VOC_MONK = 9;
inline constexpr size_t BOT_VOC_SLOTS = 10;
inline constexpr uint8_t kBotBaseVocs[] = { 1, 2, 3, 4, BOT_BASE_VOC_MONK };
inline constexpr bool isBotBaseVoc(uint8_t b) {
	return (b >= 1 && b <= 4) || b == BOT_BASE_VOC_MONK;
}
// The engine base vocation of a vocation id: 1-4 stay, 5-8 -> 1-4, monk 9 / exalted monk 10 -> 9,
// anything else -> knight (4). The ONE mapping: BotEngine::getBaseVocation forwards here.
inline constexpr uint8_t botBaseVocOf(uint16_t vocId) {
	if (vocId >= 5 && vocId <= 8) {
		return static_cast<uint8_t>(vocId - 4);
	}
	if (vocId >= 1 && vocId <= 4) {
		return static_cast<uint8_t>(vocId);
	}
	if (vocId == 9 || vocId == 10) {
		return BOT_BASE_VOC_MONK;
	}
	return 4;
}
static_assert(botBaseVocOf(9) == BOT_BASE_VOC_MONK && botBaseVocOf(10) == BOT_BASE_VOC_MONK);
static_assert(botBaseVocOf(5) == 1 && botBaseVocOf(8) == 4 && botBaseVocOf(3) == 3);
// Promoted vocation id of a base vocation: 1-4 -> 5-8, monk 9 -> exalted monk 10.
inline constexpr uint16_t promotedVocId(uint8_t baseVoc) {
	return baseVoc == BOT_BASE_VOC_MONK ? 10 : static_cast<uint16_t>(baseVoc + 4);
}

inline uint8_t parseVocShorthand(const std::string& s) {
	if (s == "ek" || s == "knight" || s == "elite knight") return 4;
	if (s == "mk" || s == "em" || s == "monk" || s == "exalted monk") return BOT_BASE_VOC_MONK;
	if (s == "ed" || s == "druid" || s == "elder druid") return 2;
	if (s == "ms" || s == "sorcerer" || s == "master sorcerer") return 1;
	if (s == "rp" || s == "paladin" || s == "royal paladin") return 3;
	return 0;
}

inline const char* vocShortName(uint8_t baseVoc) {
	switch (baseVoc) {
		case 1: return "MS";
		case 2: return "ED";
		case 3: return "RP";
		case 4: return "EK";
		case BOT_BASE_VOC_MONK: return "MK";
		default: return "??";
	}
}

// Find open walkable tiles around a position (for summoning bots)
inline std::vector<Position> findOpenTilesAround(const Position& center, int32_t count) {
	std::vector<Position> tiles;
	static const int32_t offsets[][2] = {
		{-1, 0}, {1, 0}, {0, -1}, {0, 1},
		{-1, -1}, {1, -1}, {-1, 1}, {1, 1},
	};
	for (const auto& off : offsets) {
		if (static_cast<int32_t>(tiles.size()) >= count) break;
		Position checkPos(center.x + off[0], center.y + off[1], center.z);
		auto tile = g_game().map.getTile(checkPos);
		if (tile && !tile->hasFlag(TILESTATE_BLOCKPATH) && !tile->hasFlag(TILESTATE_FLOORCHANGE)
			&& !tile->getTopVisibleCreature(nullptr)) {
			tiles.push_back(checkPos);
		}
	}
	return tiles;
}

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// Track doors that failed to open (key/quest doors, etc.) — skip retries for 60 seconds
inline std::unordered_map<Position, int64_t> s_failedDoors;

inline constexpr int64_t DOOR_RETRY_COOLDOWN_MS = 60000;

// Per-bot breadcrumb trail of recent target positions (for door tracking during chase)
inline constexpr size_t TARGET_TRAIL_SIZE = 30;

struct TargetTrail {
	std::array<Position, TARGET_TRAIL_SIZE> positions {};
	size_t head = 0;
	size_t count = 0;
	void add(const Position& pos) {
		// Don't add duplicate consecutive positions
		if (count > 0) {
			size_t lastIdx = (head + TARGET_TRAIL_SIZE - 1) % TARGET_TRAIL_SIZE;
			if (positions[lastIdx] == pos) return;
		}
		positions[head] = pos;
		head = (head + 1) % TARGET_TRAIL_SIZE;
		if (count < TARGET_TRAIL_SIZE) count++;
	}
	void clear() { head = 0; count = 0; }
};

inline std::unordered_map<uint32_t, TargetTrail> s_targetTrail;

// Effective jitter mask: config value clamped to [0,7] (Opus review — a larger
// mask widens the A* frontier and risks exceeding the node budget).
inline int32_t botNavJitterMaskClamped() {
	int32_t m = g_configManager().getNumber(BOT_NAV_JITTER_MASK);
	return m < 0 ? 0 : (m > 7 ? 7 : m);
}

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// Find a random walkable tile near a POI position within radius.
// If requirePZ is true, only returns PZ tiles. If false, only non-PZ tiles.
// If either is -1, no PZ filter is applied.
inline Position findRandomTileNear(const Position& center, int32_t radius, int pzFilter = -1) {
	std::vector<Position> candidates;
	for (int32_t dx = -radius; dx <= radius; dx++) {
		for (int32_t dy = -radius; dy <= radius; dy++) {
			Position pos;
			pos.x = static_cast<uint16_t>(static_cast<int32_t>(center.x) + dx);
			pos.y = static_cast<uint16_t>(static_cast<int32_t>(center.y) + dy);
			pos.z = center.z;

			auto tile = g_game().map.getTile(pos);
			if (!tile) continue;
			if (tile->hasFlag(TILESTATE_BLOCKSOLID) || tile->hasFlag(TILESTATE_BLOCKPATH)) continue;
			if (tile->hasFlag(TILESTATE_FLOORCHANGE)) continue;
			bool isPZ = tile->hasFlag(TILESTATE_PROTECTIONZONE);
			if (pzFilter == 1 && !isPZ) continue;
			if (pzFilter == 0 && isPZ) continue;
			candidates.push_back(pos);
		}
	}
	if (candidates.empty()) return Position();
	return candidates[uniform_random(0, static_cast<int32_t>(candidates.size()) - 1)];
}

// Find a random non-PZ tile adjacent to PZ boundary near a reference position.
// This simulates "just outside the depot/boat" — the PZ edge.
inline Position findPZBoundaryTile(const Position& center, int32_t searchRadius) {
	std::vector<Position> candidates;
	static constexpr int32_t adj[] = { 0, 1, 0, -1, 1, 1, -1, -1 };
	static constexpr int32_t adjY[] = { -1, 0, 1, 0, -1, 1, 1, -1 };

	for (int32_t dx = -searchRadius; dx <= searchRadius; dx++) {
		for (int32_t dy = -searchRadius; dy <= searchRadius; dy++) {
			Position pos;
			pos.x = static_cast<uint16_t>(static_cast<int32_t>(center.x) + dx);
			pos.y = static_cast<uint16_t>(static_cast<int32_t>(center.y) + dy);
			pos.z = center.z;

			auto tile = g_game().map.getTile(pos);
			if (!tile) continue;
			if (tile->hasFlag(TILESTATE_PROTECTIONZONE)) continue; // Must be non-PZ
			if (tile->hasFlag(TILESTATE_BLOCKSOLID) || tile->hasFlag(TILESTATE_BLOCKPATH)) continue;
			if (tile->hasFlag(TILESTATE_FLOORCHANGE)) continue;

			// Check if any adjacent tile is PZ (boundary condition)
			bool adjacentToPZ = false;
			for (int d = 0; d < 8; d++) {
				Position neighbor;
				neighbor.x = static_cast<uint16_t>(static_cast<int32_t>(pos.x) + adj[d]);
				neighbor.y = static_cast<uint16_t>(static_cast<int32_t>(pos.y) + adjY[d]);
				neighbor.z = pos.z;
				auto nTile = g_game().map.getTile(neighbor);
				if (nTile && nTile->hasFlag(TILESTATE_PROTECTIONZONE)) {
					adjacentToPZ = true;
					break;
				}
			}
			if (adjacentToPZ) {
				candidates.push_back(pos);
			}
		}
	}
	if (candidates.empty()) return Position();
	return candidates[uniform_random(0, static_cast<int32_t>(candidates.size()) - 1)];
}

// Adventurer's Stone island + dungeon bbox (route_id=19689 waypoint extent + 5-tile margin).
// Bots here must NOT have townId snapped to Rookgaard (the geographically-nearest temple) —
// they retain origin town so the Adv Stone return MoveEvent (uses advStoneStartTownId, NOT
// townId) ends at the bot's birth temple. Without this guard, syncTownIdToPos sets townId=3
// (Rookgaard) which has no boat → startTravel falls into findNearestRecoveryRoute loop.
inline bool isOnAdvStoneIsland(const Position& pos) {
	if (pos.x < 32187 || pos.x > 32216) return false;
	if (pos.y < 32270 || pos.y > 32310) return false;
	return pos.z == 6 || pos.z == 7;
}

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// Per-bot target HP tracking for the 10-second HP-not-decreasing timeout
// Key: bot player ID → (last observed HP, last time HP decreased)
inline std::unordered_map<uint32_t, std::pair<int32_t, int64_t>> s_targetHpTracker;

// Key: bot player ID → creature ID of the tracked target (reset on target change)
inline std::unordered_map<uint32_t, uint32_t> s_lastTrackedTargetId;

// Per-bot z-change timestamp for grace period (suppress attacks after floor change)
inline std::unordered_map<uint32_t, int64_t> s_lastZChangeTime;

// #386 GRACE-FC: the last floor change, latched where processBot detects it. followWaypoints' walk-on FC
// arrival used to read the evidence (lastPos on the waypoint's floor, currentPos off it) only from the
// lastPos/currentPos pair, which processBot overwrites on EVERY run -- so the arrival existed for one
// processBot only, and only inside the 500 ms grace window. A target on the landing tile (doHuntPatrol
// returns before followWaypoints while huntTargetId is set), a corpse open, a lure pace or a straggler hold
// on that run lost it, the grace ran out during the fight, and the bot walked back to the hole/stairs
// (hunts 82 and 11). The latch keeps the evidence until it is used, replaced by the next floor change, or
// ZCHANGE_LATCH_MS old; the bot must still be on the landing floor within ZCHANGE_LATCH_RADIUS of where it
// landed (a fight may chase a few tiles; a teleport breaks it). Telemetry `[GRACE_FC] late-arrival`.
struct ZChangeLatch {
	Position from;
	Position to;
	int64_t atMs = 0;
};
inline std::unordered_map<uint32_t, ZChangeLatch> s_zChangeLatch;
inline constexpr int64_t ZCHANGE_LATCH_MS = 60000;
inline constexpr int32_t ZCHANGE_LATCH_RADIUS = 10;
inline uint64_t s_graceFcLateArrivals = 0;   // cumulative, arrivals only the latch saw

// Per-bot consecutive FC scan failure count (stop after 5 until reroll)
inline std::unordered_map<uint32_t, uint8_t> s_fcConsecutiveFailures;

// Per-bot depot locker blacklist (positions that failed to reach)
inline std::unordered_map<uint32_t, std::vector<Position>> s_depotBlacklist;

// ---------------------------------------------------------------------------
// BOT_SHRINE_IDLE — reward / imbuing shrines as ambient POI destinations
// ---------------------------------------------------------------------------
//
// Discovery is a RUNTIME SCAN, deliberately: findNearbyShrines is a near-clone of
// findReachableDepotLocker (bot_waypoint.cpp) and inherits everything that function already
// learned the hard way — the z-1..z+1 band with a cross-z distance penalty so a same-z
// candidate STRICTLY outranks a cross-z one, the "free non-FC adjacency" scoring that keeps a
// bot off stair tiles A* refuses to path onto, occupancy, and demote-don't-exclude ranking.
// Building a swept index instead would have meant a ZCACHE_VERSION bump and a ~21s synchronous
// dispatcher freeze on the next boot to re-derive facts this scan gets for free.
//
// There is no TILESTATE for a shrine, so the predicate is an item-id compare against the tile's
// item list.
//
// THE AUTHORITY FOR THESE IDS IS THE LUA ACTION REGISTRATION, NOT THE MAP. That distinction was
// got wrong once and it cost ~90% of the feature's coverage, so it is worth stating plainly: the
// first version of this list was derived from an OTBM scan and excluded every id the scan did not
// find, on the reasoning that they were "unplaced store variants". The OTBM holds the map's
// ORIGINAL furniture; house contents are restored at runtime from the tile_store blobs, so a
// store-bought shrine standing in a house can NEVER appear in an OTBM scan. Measured after the
// fact: 153 houses hold a gilded imbuing shrine (25182/25183) and 133 a shiny reward shrine
// (25722/25723), against 33 shrines placed on the map — so the omitted ids were the overwhelming
// majority. The same blind spot is why buildHouseInteriorIndex cannot see them either.
//
// Registered by (dataPackDirectory = "data-otservbr-global", coreDirectory = "data"):
//   data/scripts/actions/objects/daily_reward_shrine.lua
//       -> 25720, 25721, 25722, 25723, 25802, 25803
//   data-otservbr-global/scripts/actions/object/imbuement_shrine.lua
//       -> 25060, 25061, 25174, 25175, 25182, 25183, 24964
//
// 25174/25175 and 25720/25721 currently have zero placements anywhere, and are listed anyway:
// they are registered and store-purchasable, so a placement tomorrow must not require a code
// change. That is the same inference error in reverse.
//
// 24964 is deliberately NOT here: it is an "imbuing crystal", a Shaper QUEST ITEM, not a shrine.
// data-canary's variant of the action registers a different set (25103/25104/25202); it is not
// the active data pack, so those ids are decorative here and are excluded.
inline constexpr uint16_t kRewardShrineIds[]  = { 25720, 25721, 25722, 25723, 25802, 25803 };
inline constexpr uint16_t kImbuingShrineIds[] = { 25060, 25061, 25174, 25175, 25182, 25183 };

// 1 = reward, 2 = imbuing. 0 means "not a shrine tile". Kept as a small int rather than an enum
// class because it indexes ShrineMemo's arrays and crosses into BotPOI-adjacent code.
inline constexpr uint8_t SHRINE_KIND_REWARD  = 1;
inline constexpr uint8_t SHRINE_KIND_IMBUING = 2;

// Wider than the locker scan's +-MAP_MAX_VIEW_PORT_X (11). Measured against a full OTBM scan of
// all 58 map-placed shrines: with BOTH the depot and temple anchors scanned and merged, radius 15
// at dz<=1 reaches the imbuing shrine of 17/17 towns and the reward shrine of 16/17 (Carlin's
// nearest reward shrine sits at z=9, two floors under its z=7 anchors, outside the z band). At
// radius 11 the imbuing coverage drops to 16/17 — Kazordoon's is 14 tiles out.
inline constexpr int32_t SHRINE_SCAN_RADIUS = 15;

// P1 (bot-centred) radius. MAP_MAX_VIEW_PORT_X, the same figure findReachableDepotLocker uses and
// for the same reason: the semantic is "a shrine the bot can SEE". Anything further out is P2's
// job. Deliberately smaller than SHRINE_SCAN_RADIUS because P1 cannot be memoized — it is
// bot-relative, so it runs per gated reroll, while P2 runs once per town for the engine's life.
inline constexpr int32_t SHRINE_LOCAL_RADIUS = MAP_MAX_VIEW_PORT_X;

// findReachableDepotLocker uses 2*MAP_MAX_VIEW_PORT_X + 1 because that is ITS radius: the penalty
// only guarantees "any same-z beats any cross-z" if it exceeds the largest in-band Manhattan
// distance. Ours is a wider scan, so the constant is rescaled with it. Leaving it at the locker's
// value would let a near cross-z shrine outrank a far same-z one and reintroduce the up/down FC
// churn that penalty exists to kill.
inline constexpr int32_t SHRINE_CROSS_Z_PENALTY = 2 * SHRINE_SCAN_RADIUS + 1;

// A shrine is always within ~15 of a town anchor, but the BOT can be arbitrarily far from that
// anchor while findNearestTown still returns the town — see the Adventurer's Stone island case
// where a bot's nearest town resolved to Rookgaard from across the world. Without this gate the
// only bound on the walk is the 240s stale-target teardown, i.e. a self-limiting four-minute
// failure loop. Same figure and rationale as NPC_VISIT_MAX_DIST (bot_poi.cpp).
inline constexpr int32_t SHRINE_OFFER_MAX_CHEB = 150;

// Which way to look to see `target` from `from`. Shared by the shrine POI and the house SHRINE
// sub-activity, because both must agree on it: internalCreatureTurn is 4-DIRECTIONAL, so the
// stand tile is always a CARDINAL neighbour of the shrine by construction on both paths, and
// this collapses to the one correct direction. A diagonal stand tile could not face a shrine
// at all, which is why neither path is allowed to pick one.
inline Direction shrineFacingDir(const Position& from, const Position& target) {
	if (target.y < from.y) return DIRECTION_NORTH;
	if (target.y > from.y) return DIRECTION_SOUTH;
	if (target.x < from.x) return DIRECTION_WEST;
	return DIRECTION_EAST;
}

// One shrine tile plus the tile the bot will stand on to face it.
struct ShrineSpot {
	Position shrine;
	Position stand;
};

// Result of one scan pass. Indexed by kind-1, so [0] = reward, [1] = imbuing.
//
// House hits are SEPARATED here rather than filtered out by each caller, and the split is at
// scan time on purpose: `spot`/`found` are the best NON-house hit, so a house shrine structurally
// cannot leak into the town memo or the shrine POI no matter what a caller does. `houseSpot` is
// the best hit that sits on a house tile, with the owning houseId.
//
// The two are reached by different machinery and that is not a detail. A house shrine needs the
// door opened, a tile claim, botHouseMaxOccupants, and — the one that strands a bot —
// s_houseExitPlanner for the walk back OUT, which only endHouseVisit grants. So the shrine POI
// consumes only the non-house half, while the forced command ranks both and DELEGATES to a house
// visit when the house one is nearer. That way "go to the closest shrine" means what an operator
// expects without a shrine walk ever owning a house it cannot leave.
struct ShrineScanResult {
	ShrineSpot spot[2];              // best NON-house hit per kind
	bool       found[2] = { false, false };
	ShrineSpot houseSpot[2];         // best hit sitting on a house tile
	bool       houseFound[2] = { false, false };
	uint32_t   houseId[2] = { 0, 0 };
	// A shrine that WAS found but has no usable cardinal stand tile — every side blocked by a
	// wall or by furniture. Kept so the caller can EXPLAIN the fallback instead of silently
	// walking past it: a reward shrine three tiles away, boxed in by a wall behind, a side table
	// in front and a comfy chair on each side, is indistinguishable from "the search is broken"
	// unless the command says which it was.
	Position   blockedPos[2];
	bool       blockedFound[2] = { false, false };
};

// Per-town memo of where the shrines are. NO TTL and nothing persisted: a shrine is map
// furniture, a pure function of the map, so a stale answer is not a thing that can happen while
// the engine lives. `/cavebot reload` constructs a fresh engine and therefore drops this, which
// IS the invalidation path — a per-town refill is milliseconds.
//
// `scanned` is what makes a NEGATIVE result cheap, and it is load-bearing: Bounac and Feyrist
// have no shrine within 140-206 tiles and Carlin has no reachable reward shrine, so without a
// cached "no" every reroll that passes the gate in those towns would re-run a ~5.8k-tile scan
// forever.
struct ShrineMemo {
	ShrineSpot spot[2];
	bool       found[2] = { false, false };
	bool       scanned = false;
};
inline std::unordered_map<uint32_t /* townId */, ShrineMemo> s_shrineMemo;

// Per-bot blacklist of shrine tiles this bot failed to reach. Mirrors s_depotBlacklist, and it is
// REQUIRED rather than a nicety: the giveup path inserts the POI name into visitedPOIs and so
// self-suppresses for a generation, but the 240s stale-target teardown does NOT touch visitedPOIs.
// With exactly one shrine per kind per town, a shrine that paths plausibly and never completes
// would otherwise be re-picked by the same bot indefinitely, burning a four-minute walk each time.
// Per-bot rather than global, like the depot one, so a single bot's bad start position cannot
// blind every other bot in the town.
inline std::unordered_map<uint32_t, std::vector<Position>> s_shrineBlacklist;

inline void blacklistShrine(uint32_t guid, const Position& pos) {
	auto& bl = s_shrineBlacklist[guid];
	for (const auto& p : bl) {
		if (p.x == pos.x && p.y == pos.y && p.z == pos.z) return;
	}
	bl.push_back(pos);
}

inline bool isShrineBlacklisted(uint32_t guid, const Position& pos) {
	auto it = s_shrineBlacklist.find(guid);
	if (it == s_shrineBlacklist.end()) return false;
	for (const auto& p : it->second) {
		if (p.x == pos.x && p.y == pos.y && p.z == pos.z) return true;
	}
	return false;
}

inline void clearShrineBlacklist(uint32_t guid) {
	s_shrineBlacklist.erase(guid);
}

// BOT_NAV_REALISM Phase 7: persistent lane side, -1 left / 0 center / +1 right. Derived
// deterministically from the bot's stable walkBias personality, so a bot is consistently
// a left / center / right-hand walker across ALL its routes (more realistic than the old
// per-waypoint 9-sqm re-randomize, and stateless — no per-route bookkeeping). Center-
// weighted (~25/50/25) so most bots walk normally and the offset is a minority flavor that
// spreads a shared route without everyone crabbing to one edge. Only consulted when
// botLaneEnable is true (default off — deployed dormant, enabled during a live-observation
// session since the followWaypoints layer can't be navsim-validated offline).
inline int8_t botRouteLaneSide(const BotState& bot) {
	const uint8_t wb = bot.walkBias();
	if (wb <= 3) {
		return -1;
	}
	if (wb >= 12) {
		return 1;
	}
	return 0;
}

// BOT_NAV_REALISM Phase 10 (human-jitter pack): aggregate counters, emitted in the 5-min
// state summary instead of per-event logging (which would spam at 500 bots). Per-bot detail
// still goes to castLog, which is verbose/cast-viewer gated.
inline uint32_t s_jitterDwellCount = 0;

inline uint32_t s_jitterUturnCount = 0;

inline uint32_t s_jitterRerollCount = 0; // Phase 10 item 2: mid-route destination changes

// #289: how IDLE city routes ended, per 5-min window. midRouteComplete counts routes reported
// complete with the cursor short of the last waypoint -- the bug class; it must stay 0.
inline uint32_t s_routeEndComplete = 0;
inline uint32_t s_routeEndAbort = 0;
inline uint32_t s_routeEndReroll = 0;
inline uint32_t s_routeEndMidRouteComplete = 0;

// #288: hunt-route obstacle outcomes per 5-min window (per-attempt detail: [OBSTACLE] lines).
inline uint32_t s_obstacleOk = 0;
inline uint32_t s_obstacleFail = 0;

// #271: the Farmine elevator. action_elevator.lua (levers 2772/2773, aid 30002) teleports ONLY a
// player standing on one of these exact tiles; anywhere else the lever just flips or puffs. The
// script's own table, mirrored here (stock script untouched). Each lever is on the tile east of
// its platform (OTBM otservbr1525 scan: (33062,31527,10/12/14) (33056,31527,10/12)
// (32994,31547,4) (32992,31539,4) (32992,31539,1) (33064,31489,15)).
// Lever states: 2772 = "ready" (a use on the platform rides and flips it to 2773), 2773 = "used"
// (a use only flips it back to 2772, nobody moves). The map ships 2772; every ride leaves 2773,
// so the NEXT rider needs two pulls -- what the city routes' doubled use_with rows encode.
inline constexpr uint16_t ELEVATOR_LEVER_READY = 2772;
inline constexpr uint16_t ELEVATOR_LEVER_USED = 2773;
inline constexpr std::array<std::array<uint16_t, 3>, 9> FARMINE_ELEVATOR_TILES { {
	{ 33061, 31527, 14 }, { 33061, 31527, 12 }, { 33061, 31527, 10 }, { 32993, 31547, 4 }, { 32991, 31539, 4 },
	{ 32991, 31539, 1 }, { 33055, 31527, 12 }, { 33055, 31527, 10 }, { 33065, 31489, 15 },
} };
inline bool isElevatorLeverId(uint16_t id) {
	return id == ELEVATOR_LEVER_READY || id == ELEVATOR_LEVER_USED;
}
inline bool isElevatorTile(const Position& p) {
	for (const auto& e : FARMINE_ELEVATOR_TILES) {
		if (p.x == e[0] && p.y == e[1] && p.z == e[2]) {
			return true;
		}
	}
	return false;
}
// The platform nearest `hint` (same floor, Chebyshev <= 2). A use_with row names either the
// platform (hunts 1248-1252) or the lever (the Farmine city routes); both are within 2.
inline bool elevatorTileNear(const Position& hint, Position& out) {
	int32_t best = 3;
	for (const auto& e : FARMINE_ELEVATOR_TILES) {
		if (e[2] != hint.z) {
			continue;
		}
		const int32_t d = std::max(std::abs(static_cast<int32_t>(hint.x) - e[0]), std::abs(static_cast<int32_t>(hint.y) - e[1]));
		if (d < best) {
			best = d;
			out = Position(e[0], e[1], static_cast<uint8_t>(e[2]));
		}
	}
	return best <= 2;
}
// #271 telemetry, per 5-min window: [ELEVATOR] summary (per ride: [ELEVATOR] lines).
inline uint32_t s_elev5mRides = 0, s_elev5mFlips = 0, s_elev5mWaits = 0, s_elev5mWalks = 0;
inline uint32_t s_elev5mTimeouts = 0, s_elev5mAbsent = 0, s_elev5mStandWaits = 0, s_elev5mSkipped = 0;
struct ElevatorRide {
	Position platform;
	int64_t startMs = 0, lastMs = 0, nextUseMs = 0, waitSinceMs = 0;
	uint32_t uses = 0, waitTicks = 0, walkTries = 0;
};
inline std::unordered_map<uint32_t, ElevatorRide> s_elevatorRide;     // guid -> ride in progress
inline std::unordered_map<uint32_t, int64_t> s_elevatorStandWait;     // guid -> waiting for a taken platform since
inline constexpr int64_t ELEVATOR_RIDE_MS = 25000;                    // whole ride budget (walk on + wait + pulls)
inline constexpr uint32_t ELEVATOR_MAX_USES = 3;                       // ready = 1 pull, used = 2; one spare

// BOT_NAV_REALISM Phase 7 telemetry: how often a lane-offset bot actually walked its lane
// tile vs. fell back to the waypoint centre (narrow street / occupied / unwalkable). Makes
// the lane layer verifiable from the journal alone — the offline navsim only covers the
// kernel, not followWaypoints. Emitted in the 5-min state summary.
inline uint32_t s_laneOffsetUsed = 0;

inline uint32_t s_laneCenterFallback = 0;

inline uint32_t s_laneReserveClash = 0; // lane tile lost to another bot's reservation this tick

// BOT_NAV_REALISM Phase 7 crowd safety: lane tiles claimed this tick, so two bots walking the
// same route never target the same offset tile in one dispatcher window. Same pattern as
// s_partyFollowReservedThisTick; cleared at the top of tick(). Packed x/y/z key.
inline std::unordered_set<uint64_t> s_laneReservedThisTick;

// BOT_NAV_REALISM Phase 4b (route phase desync) telemetry: how many route entries were
// phase-scattered and the summed start offset (as % of route length) so the 5-min summary
// can report a mean. Proves the scatter engages and isn't degenerate (all near 0%).
inline uint32_t s_desyncScattered = 0;

inline uint32_t s_desyncPhaseSumPct = 0;

// Entries suppressed by the quest / discontinuity guards below (returned 0 instead of a
// scattered index). Reported in the 5-min summary so the guard is visibly firing rather
// than silently indistinguishable from "desync is off".
inline uint32_t s_desyncSuppressed = 0;

// Walk-range-restricted entries (the after-travel site only — see botPatrolEntryIdx's nearPos).
// `Matched` = the bot walked into its patrol from where it stood, no teleport. `None` = no legal
// candidate was within range and the caller fell back to the unrestricted roll + bridge. The ratio
// is the acceptance signal for the gratuitous-teleport fix: `None` should track the ~101 of 215
// scripts that structurally have no near candidate, and `Matched` should be non-zero from the first
// hunt entry onward.
inline uint32_t s_desyncNearMatched = 0;

inline uint32_t s_desyncNearNone = 0;

// True when a patrol waypoint is a positional discontinuity — a point the bot cannot walk
// PAST on foot, so no index beyond it is a legal scatter target.
//
// TELEPORT is always one. USE_WITH is overloaded and needs the sub-form checked
// (handleActionWaypoint):
//   itemId > 0                  -> useItemEx with a created item; a shovel or rope MOVES
//                                  the bot, so treat as a discontinuity
//   itemId == 0, "tile_item:"   -> harvest node (Oramond juicy roots); provably stationary
//   itemId == 0, generic        -> lever/switch, and the carpet/wagon/shrine cases the
//                                  teleport detector treats as expected route TPs
// Unknown levers are assumed to move the bot: conservative in the safe direction.
inline bool botIsRouteDiscontinuity(const Waypoint& wpt) {
	if (wpt.type == WaypointType::TELEPORT) {
		return true;
	}
	if (wpt.type != WaypointType::USE_WITH) {
		return false;
	}
	if (wpt.itemId == 0 && wpt.extraData.rfind("tile_item:", 0) == 0) {
		return false;
	}
	return true;
}

// Sentinel for beginHuntPhase's optional pre-chosen PATROLLING entry index: "no index
// supplied, roll one". SIZE_MAX can never be a valid waypoint index.
inline constexpr size_t kNoPatrolIdx = SIZE_MAX;

// BOT_NAV_REALISM Phase 4b: pick the patrol-loop entry index for a bot. Returns 0 (loop head,
// legacy behavior) when desync is off / the loop is too short / no safe tile exists; otherwise a
// random plain-NODE index so bots entering the same loop don't travel as a lockstep cohort.
// Shared by BOTH patrol-entry paths — the live beginHuntPhase AND the hibernated virtual sim.
// (Live testing showed the virtual sim is actually the DOMINANT path: with most bots hibernated,
// they transition to PATROLLING virtually and resume it on wake without ever calling
// beginHuntPhase, so desyncing only the live path would have left the common case in lockstep.)
//
// `nearPos`/`nearMaxDist` (2026-08-05) restrict the roll to candidates the bot could WALK to from
// where it already stands, and return kNoPatrolIdx when no such candidate exists so the caller can
// decide what to do. Exactly ONE caller passes them: the after-travel patrol entry in doHuntPatrol's
// TRAVEL_TO completion. That site is the only one of four that reaches here with the bot having
// actually walked an authored travelToWaypoints route to its terminus — a terminus authored to land
// it near the patrol head (script 2085 "Falcons": travel_to seq 80 is 3 tiles from hunt_patrol seq 0,
// same z). Without this filter the unrestricted roll picked an index elsewhere in the loop and the
// caller's >30-tile bridge teleported the bot there, discarding the whole walk: measured over the 215
// enabled non-quest hunt scripts with both phases, 87.7% of legal rolls land >30 tiles or off-z from
// the arrival point, and 206 of 215 scripts exceed 50%. The other three entry sites teleport
// regardless of index (no travel route, or the travel budget is spent), so desync is free there and
// they deliberately do NOT pass these.
//
// The filter lives HERE rather than at the call site because this function owns the legality rules
// (the `limit` discontinuity cutoff and the NODE/isWalkOnFc test); re-deriving them at the call site
// would fork the candidate set. Distance is a spatial cutoff and `limit` a sequence cutoff — they are
// independent ANDs over the same candidate, no interaction.
//
// #331: `walkCost` (optional, with nearPos) prices each near candidate in walk steps from the bot
// (the planner's step field; -1 = not walkable). Chebyshev alone let the roll pick a node 95-114
// walked tiles away behind a wall (1213, 1272). With it, unwalkable candidates are dropped and the
// roll is restricted to candidates within PATROL_ENTRY_WALK_SLACK of the nearest one -- still a
// random pick, so the desync survives, but never a long detour. `walkOut` reports the pick for the
// [HUNT_ENTRY] line; walkOut->unreachable means near candidates existed but none was walkable.
struct PatrolEntryWalk {
	int32_t steps = -1;      // walk steps to the chosen candidate
	int32_t best = -1;       // walk steps to the nearest walkable candidate
	uint32_t nearby = 0;     // legal candidates within nearMaxDist on the bot's floor
	uint32_t walkable = 0;   // ... of those, reachable on foot
	uint32_t eligible = 0;   // ... of those, within the slack of the best
	bool unreachable = false;
};
inline int32_t patrolEntryWalkSlack(int32_t best) {
	return best + std::max<int32_t>(2, best / 2); // <= 1.5x the best, +2 for the shortest walks
}

inline size_t botPatrolEntryIdx(const std::vector<Waypoint>& patrolWaypoints, const HuntScript& script,
                               const Position* nearPos = nullptr, int32_t nearMaxDist = 0,
                               const std::function<int32_t(const Position&)>& walkCost = {},
                               PatrolEntryWalk* walkOut = nullptr) {
	if (!g_configManager().getBoolean(BOT_ROUTE_PHASE_DESYNC)) {
		// Desync off: entry is the authored loop head, and any teleport the caller then does is
		// caused by real geometry, not by a roll. Nothing for the near-filter to fix.
		return 0;
	}
	const size_t n = patrolWaypoints.size();
	if (n < 4) {
		return 0;
	}
	// A quest is a linear one-shot walkthrough, not a loop — entering it halfway is
	// meaningless even where the tiles happen to be reachable. The engine already encodes
	// this elsewhere: the virtual sim treats a patrol wrap as "quest complete". Scattering
	// one also silently broke that check, since a quest entered at index 45 of 122 was
	// declared finished after walking only the tail.
	if (script.isQuest || script.scriptCategory == "quest") {
		s_desyncSuppressed++;
		return 0;
	}
	// Everything at or beyond the first positional discontinuity is on the far side of a
	// jump the pathfinder cannot make, so it is not a legal entry point. 59 enabled scripts
	// carry one of these inside hunt_patrol.
	size_t limit = n;
	for (size_t i = 0; i < n; i++) {
		if (botIsRouteDiscontinuity(patrolWaypoints[i])) {
			limit = i;
			break;
		}
	}
	if (limit < 4) {
		s_desyncSuppressed++;
		return 0;
	}
	const size_t start = static_cast<size_t>(uniform_random(0, static_cast<int32_t>(limit) - 1));
	// #331: with a walk cost, price every near candidate first; the roll below then only accepts
	// candidates within the slack of the nearest walkable one.
	int32_t walkMax = -1;
	std::vector<int32_t> walkSteps;
	if (nearPos != nullptr && walkCost) {
		walkSteps.assign(limit, -1);
		int32_t best = -1;
		uint32_t nearCount = 0, walkableCount = 0;
		for (size_t i = 0; i < limit; i++) {
			const auto& w = patrolWaypoints[i];
			if (w.type != WaypointType::NODE || w.isWalkOnFc || w.pos.z != nearPos->z) {
				continue;
			}
			const int32_t cd = std::max(std::abs(static_cast<int32_t>(w.pos.x) - static_cast<int32_t>(nearPos->x)),
				std::abs(static_cast<int32_t>(w.pos.y) - static_cast<int32_t>(nearPos->y)));
			if (cd > nearMaxDist) {
				continue;
			}
			nearCount++;
			const int32_t st = walkCost(w.pos);
			walkSteps[i] = st;
			if (st >= 0) {
				walkableCount++;
				if (best < 0 || st < best) {
					best = st;
				}
			}
		}
		if (walkOut != nullptr) {
			walkOut->nearby = nearCount;
			walkOut->walkable = walkableCount;
			walkOut->best = best;
		}
		if (best < 0) {
			if (walkOut != nullptr) {
				walkOut->unreachable = nearCount > 0;
			}
			s_desyncNearNone++;
			return kNoPatrolIdx;
		}
		walkMax = patrolEntryWalkSlack(best);
		if (walkOut != nullptr) {
			for (size_t i = 0; i < limit; i++) {
				if (walkSteps[i] >= 0 && walkSteps[i] <= walkMax) {
					walkOut->eligible++;
				}
			}
		}
	}
	for (size_t probe = 0; probe < limit; probe++) {
		const size_t cand = (start + probe) % limit;
		const auto& wpt = patrolWaypoints[cand];
		// Never scatter onto an FC/ladder/door/action tile — those must be entered deliberately.
		if (wpt.type == WaypointType::NODE && !wpt.isWalkOnFc) {
			// Walk-range restriction, when the caller asked for one. Same-floor and within
			// nearMaxDist Chebyshev of where the bot actually is, i.e. reachable on foot without
			// the caller having to teleport. Mirrors the caller's own bridge test so the two can
			// never disagree about what counts as "close enough".
			if (nearPos != nullptr) {
				if (wpt.pos.z != nearPos->z) {
					continue;
				}
				const int32_t cd = std::max(
					std::abs(static_cast<int32_t>(wpt.pos.x) - static_cast<int32_t>(nearPos->x)),
					std::abs(static_cast<int32_t>(wpt.pos.y) - static_cast<int32_t>(nearPos->y)));
				if (cd > nearMaxDist) {
					continue;
				}
				if (walkMax >= 0) {
					if (walkSteps[cand] < 0 || walkSteps[cand] > walkMax) {
						continue;
					}
					if (walkOut != nullptr) {
						walkOut->steps = walkSteps[cand];
					}
				}
			}
			if (cand > 0) {
				s_desyncScattered++;
				s_desyncPhaseSumPct += static_cast<uint32_t>(cand * 100 / n);
			}
			if (nearPos != nullptr) {
				s_desyncNearMatched++;
			}
			return cand;
		}
	}
	if (nearPos != nullptr) {
		// No legal candidate within walking range. Signal the caller rather than returning 0 —
		// index 0 is not necessarily near either, and the caller needs to distinguish "walk to
		// this one" from "fall through to the unrestricted roll and bridge as before".
		s_desyncNearNone++;
		return kNoPatrolIdx;
	}
	s_desyncSuppressed++;
	return 0;
}

// BOT_HUNT_ENTRY_AND_TELEPORT_SAFETY Phase 3/4 telemetry. Aggregated into the 5-min state
// summary rather than logged per event — castLog is cast-viewer gated and would be invisible
// for the population at large.
inline uint32_t s_tpSafeRepairs = 0;    // unsafe landing relocated by the spiral/temple tail
inline uint32_t s_tpSafeRewinds = 0;    // unsafe landing resolved by rewinding the route
inline uint32_t s_tpSafeRefused = 0;    // rewind refused (budget spent, or an action in the span)
inline uint32_t s_tpSafeLastResort = 0; // tail exhausted every option — should stay 0
inline uint32_t s_tpSafeWakeRepairs = 0;      // chooseWakePosition fell through to the tail
inline uint32_t s_tpSafeFormationRepairs = 0; // party formation placement repaired

// Per-bot rewind allowance, one per route entry. Reset wherever a route entry happens
// (beginHuntPhase except its nested PATROLLING self-call, findNearestRecoveryRoute,
// startCityRoute, activateBot) and erased in deactivateBot. `inline`, not `static`: a
// file-scope static here would give each of the 15 engine TUs its own copy.
inline std::unordered_map<uint32_t, uint8_t> s_tpRewindBudget;

inline void resetTpRewindBudget(uint32_t guid) {
	s_tpRewindBudget[guid] = 1;
}

// Quests are SHARED between bots, not 1-bot-reserved like a hunt spawn: a linear
// walkthrough is not a spawn to camp, so several bots may be inside one at a time. The only
// gate is how soon the NEXT bot may start it. scriptId -> last start time.
//
// Deliberately NOT erased in deactivateBot: this is keyed by script, not by bot, and a bot
// hibernating must not reset a cooldown that exists to space out OTHER bots. Bounded by the
// script count. `/cavebot reload` dlcloses the .so and wipes it, which resets every quest to
// "never started" — self-healing and bounded by the small quest-bot population.
inline std::unordered_map<uint32_t, int64_t> s_questLastStart;

inline bool botQuestOnCooldown(uint32_t scriptId) {
	auto it = s_questLastStart.find(scriptId);
	if (it == s_questLastStart.end()) return false;
	const int64_t cooldownMs =
		static_cast<int64_t>(g_configManager().getNumber(BOT_QUEST_SCRIPT_COOLDOWN_SEC)) * 1000LL;
	return (OTSYS_TIME() - it->second) < cooldownMs;
}

inline void botStampQuestStart(uint32_t scriptId) {
	s_questLastStart[scriptId] = OTSYS_TIME();
}

// Per-bot depot walk retry counter (idle ticks without arriving)
inline std::unordered_map<uint32_t, uint8_t> s_depotWalkRetries;

inline constexpr int64_t LEAVING_PHASE_MAX_MS = 300000;  // 5 min max total in LEAVING

inline constexpr int64_t HUNT_TRAVEL_MAX_MS = 300000;    // 5 min max in TRAVEL_TO before teleport to spawn

// How far the bot may be from its chosen patrol ENTRY waypoint before the engine bridges the gap
// with a teleport instead of walking it. Named because two things must agree on it: the bridge test
// itself, and botPatrolEntryIdx's walk-range filter (nearPos/nearMaxDist) which exists precisely to
// stop the desync roll from manufacturing a gap this test then has to bridge. If they disagree, the
// filter picks an entry the bridge still teleports to and the fix is silently inert.
inline constexpr int32_t HUNT_PATROL_ENTRY_BRIDGE_DIST = 30;

// How long a bot may spend trying to reach an NPC_INTERACT waypoint before it settles for
// "close enough" (<=3 tiles, same z) and greets from there. This is the pre-2026-08-05 behavior
// kept as a floor: NPC_INTERACT used to arrive at <=3 unconditionally, so any route whose
// waypoint is authored somewhere the bot cannot actually stand still completes — just 8s later
// instead of instantly. Canary's NPC isInTalkRange default is 4, so a greet from 3 still lands.
inline constexpr int64_t NPC_APPROACH_GRACE_MS = 8000;

// ============================================================================
// Quest phase budgets. A quest runs travel_to -> hunt_patrol -> travel_from ONCE, and the
// walkthroughs are long, so the hunt-tuned budgets cut them mid-route — a skipped phase by
// another name.
//
// THE NUMBERS ARE NOT INDEPENDENT. doHunting applies an absolute, phase-agnostic ceiling
// measured from huntStartTime (bot_hunt.cpp, "safety timeout"), and huntStartTime is NOT reset
// at the PATROLLING->LEAVING transition. So every per-phase budget below has to fit INSIDE that
// ceiling or it is fiction. The original 300s margin against a 3600s ceiling meant a quest
// patrol ran to the 55-minute mark and LEAVING got five minutes, not the twenty its own
// constant claimed — and abortHunt does not walk travel_from, so the authored return leg was
// lost again for exactly the long quests that need it.
//
// Worst case with the values below:
//   PREPARING   <= 300s          (RESUPPLY_TIMEOUT, its own independent clock)
//   TRAVEL_TO   <= 1200s         (QUEST_TRAVEL_MAX_MS)
//   PATROLLING  until huntStartTime + (5400 - 1800) = 3600s   (huntEndTime, ABSOLUTE)
//   LEAVING     <= 1200s         -> worst case ends at 4800s
//   CEILING        5400s         (QUEST_SAFETY_TIMEOUT)      => 600s slack.
//
// If you change ONE of these, redo that table.
//
// ---------------------------------------------------------------------------
// Absolute hunt ceilings — the same interlock, for the other two script kinds.
// All three are read at exactly ONE place: doHunting's safety check in bot_hunt.cpp.
//
// ORDINARY HUNT (HUNT_SAFETY_TIMEOUT = 5400):
//   PREPARING   <= 300s   (RESUPPLY_TIMEOUT, own clock)
//   TRAVEL_TO   <= 300s   (HUNT_TRAVEL_MAX_MS, own clock)
//   PATROLLING  until huntEndTime = huntStartTime + botHuntTimeMin..MaxSec (1200-2400s),
//               PLUS the remainder of the current patrol lap — the loop-boundary hunt end
//               only acts on the clock once huntWaypointIdx >= patrolWaypoints.size().
//               This is the ONLY phase with no per-phase clock of its own.
//   LEAVING     <= 300s   (LEAVING_PHASE_MAX_MS, own clock)
//   RESUPPLYING <= 300s   (RESUPPLY_TIMEOUT, own clock)
//   The binding constraint is NOT the live path (which lands near 3000s) but the VIRTUAL sim,
//   which enforces none of the above and whose joint worst case is 4030s. => 1370s slack.
//
// PARTY HUNT (PARTY_SAFETY_TIMEOUT = 12600):
//   PATROLLING  until huntEndTime = huntStartTime + PARTY_HUNT_TIME_MIN..MAX (7200-10800s)
//   + the same four 300s phase clocks + a lap remainder  => 1800s reserved above the max.
//   Before 2026-08-05 this was HUNT_SAFETY_TIMEOUT, which is LOWER than PARTY_HUNT_TIME_MIN,
//   so no party hunt ever reached its own huntEndTime.
// ---------------------------------------------------------------------------
// ============================================================================
inline constexpr int32_t QUEST_SAFETY_TIMEOUT = 5400;      // 90 min absolute ceiling (same value as hunts since 2026-08-05, independent constant)
inline constexpr int32_t QUEST_END_MARGIN_SEC = 1800;      // 30 min reserved for TRAVEL_TO + LEAVING
inline constexpr int64_t QUEST_TRAVEL_MAX_MS = 1200000;    // 20 min in TRAVEL_TO
inline constexpr int64_t QUEST_LEAVING_MAX_MS = 1200000;   // 20 min in LEAVING

// The four quest-budget sites and the enableTeleportStand site all resolve `script` from a
// linear scan that can legitimately yield nullptr (stale or disabled huntScriptId; doHuntLeaving
// also runs with script==nullptr on the recovery-route path). One helper so the null check
// cannot be forgotten at one of them.
inline bool botScriptIsQuest(const HuntScript* script) {
	return script && (script->isQuest || script->scriptCategory == "quest");
}

// The PATROLLING->LEAVING trigger for a quest. Four writers set this (tryStartHunt, the virtual
// picker, /cavebot force-assign, and restoreSingleBotState — the last of which was missed when
// the quest budget first shipped, so a quest bot that hibernated and woke silently reverted to
// the ordinary ~25-minute hunt clock). One helper so the ceiling and the margin can never be
// paired inconsistently again.
inline int64_t botQuestHuntEndTime(int64_t huntStartTime) {
	return huntStartTime + static_cast<int64_t>(QUEST_SAFETY_TIMEOUT - QUEST_END_MARGIN_SEC) * 1000LL;
}

// Quest combat = BLOCKERS ONLY (user decision 2026-11-23, supersedes the 2026-08-05 "retaliation
// only" rule). On every leg of a quest - travel_to, hunt_patrol and travel_from alike - the bot
// fights nothing it merely sees, and nothing that merely targets or hits it: it keeps walking.
// The single fight is tryAttackBlockingMonster (bot_waypoint.cpp): an ADJACENT monster after the
// bot has been still for ~3 s, which is attacked in place (no chase, no waypoint pause).
//
// Why not "retaliation": an aggressive monster targets a player the moment it sees one (~7 tiles),
// so "targets me" was true for every wolf, snake and spider the route passed. A cast-watched
// Inquisition run logged 178 TARGET / 177 KILL / 202 LOOT in 35 minutes, all A*-chased.
//
// Every target gate (scanAndAttackMonster, hasNearbyReachableTargets, findThreatCentroid) and the
// corpse-loot gate asks this one helper, so they cannot drift apart. Healing and potions run in
// the tick loop independently of all of them, so a quest bot still heals while it walks.
// The hibernated virtual sim has no monster combat, so there is no twin to change.
inline bool botQuestFightsBlockersOnly(const HuntScript* script) {
	return botScriptIsQuest(script);
}

// Once the hunt time is up the bot finishes its lap and goes home. In a dense spawn the lap never
// closed: every fight, lured pack and kite leg held the bot at the same few waypoints, up to the 90 min
// ceiling. So: no new lure or kite when the time is up, and after HUNT_OVERTIME_FIGHT_MS a bot in good
// health fights only what blocks the way (like a quest). The hunt is aborted when no waypoint was reached
// for HUNT_OVERTIME_STUCK_MS (a lap can be 2600 tiles long, so a fixed time does not do), at the latest
// after HUNT_OVERTIME_MAX_MS.
inline constexpr int64_t HUNT_OVERTIME_FIGHT_MS = 180000;
inline constexpr int32_t HUNT_OVERTIME_DEFEND_HP_PCT = 70;
inline constexpr int64_t HUNT_OVERTIME_STUCK_MS = 240000;
inline constexpr int64_t HUNT_OVERTIME_MAX_MS = 1500000;
struct HuntOvertimeStep {
	size_t waypoint = 0;
	int64_t since = 0;
	int64_t seen = 0; // last patrol tick: a fight or a flight in between does not count as stuck
};
inline std::unordered_map<uint32_t, HuntOvertimeStep> s_huntOvertimeStep; // guid -> last waypoint reached past the time

// How long this bot patrols past its hunt time, in ms. 0 = not (quests have an absolute deadline).
inline int64_t huntOvertimeMs(const BotState& bot, const HuntScript* script) {
	if (bot.state != BotAIState::HUNTING || bot.huntPhase != HuntPhase::PATROLLING || bot.huntEndTime <= 0 || botScriptIsQuest(script)) {
		return 0;
	}
	return std::max<int64_t>(0, OTSYS_TIME() - bot.huntEndTime);
}

// The gate for every target choice and the corpse walk.
inline bool botFightsBlockersOnly(const BotState& bot, const HuntScript* script) {
	if (botQuestFightsBlockersOnly(script)) {
		return true;
	}
	if (huntOvertimeMs(bot, script) <= HUNT_OVERTIME_FIGHT_MS) {
		return false;
	}
	// A pack that follows and hurts it has to be fought, or it dies on the way out.
	const auto player = bot.getPlayer();
	return !player || static_cast<int64_t>(player->getHealth()) * 100 >= static_cast<int64_t>(player->getMaxHealth()) * HUNT_OVERTIME_DEFEND_HP_PCT;
}

// Pack (x,y,z) into uint64_t for tile-set dedup. x uint16 bits 47-32, y uint16 bits 31-16,
// z bits 7-0 — collision-free for valid map coords. Shared by the party-follow reservation
// set (mirrors chooseWakePosition's local packPos so both sets key tiles identically).
inline uint64_t packPosU64(const Position& p) {
	return (static_cast<uint64_t>(p.x) << 32) | (static_cast<uint64_t>(p.y) << 16)
		| static_cast<uint64_t>(p.z);
}

inline std::unordered_map<uint32_t, int64_t> s_retreatUntil;   // guid → time when retreat cooldown expires

inline std::unordered_map<uint32_t, int64_t> s_approachCooldown; // guid → earliest time to re-pathfind approach

inline void blacklistDepotLocker(uint32_t guid, const Position& pos) {
	auto& bl = s_depotBlacklist[guid];
	for (const auto& p : bl) {
		if (p.x == pos.x && p.y == pos.y && p.z == pos.z) return;
	}
	bl.push_back(pos);
}

inline void clearDepotBlacklist(uint32_t guid) {
	s_depotBlacklist.erase(guid);
	s_depotWalkRetries.erase(guid);
}

inline bool isFloorChangeType(WaypointType t) {
	return t == WaypointType::LADDER || t == WaypointType::ROPE ||
		   t == WaypointType::HOLE || t == WaypointType::STAIRS_UP ||
		   t == WaypointType::STAIRS_DOWN || t == WaypointType::LEVITATE_UP ||
		   t == WaypointType::LEVITATE_DOWN;
}

// #344: the patrol look-ahead skip must never jump OVER one of these rows. handleActionWaypoint
// only runs on arrival at the cursor, so a skip past a `door` row left the door closed and the
// room behind it unvisited (hunt 1268 lap: wp 33 -> wp 39 jumped its key-door room), the same way a
// skip past an NPC row lost the greet. Floor changes, doors, levers/use_with (shovel, gate
// mechanisms), machete, scripted actions, NPC stops and teleports.
inline bool isLookaheadBarrierType(WaypointType t) {
	return isFloorChangeType(t) || t == WaypointType::DOOR || t == WaypointType::ACTION
		|| t == WaypointType::MACHETE || t == WaypointType::USE_WITH || t == WaypointType::NPC_INTERACT
		|| t == WaypointType::TELEPORT;
}

// #344 telemetry: look-ahead scans that stopped at an action row while a waypoint past it was in
// range, i.e. the skips the old scan would have made. One journal line per 30 s with the total.
inline uint64_t s_lookaheadHeld = 0;
inline int64_t s_lookaheadHeldLogMs = 0;
inline void noteLookaheadHeld(const std::string& botName, const char* site, WaypointType barrier, size_t barrierIdx,
                              size_t wouldSkipTo, size_t routeLen) {
	++s_lookaheadHeld;
	const int64_t now = OTSYS_TIME();
	if (now - s_lookaheadHeldLogMs >= 30000) {
		s_lookaheadHeldLogMs = now;
		botlog::debug("[LOOKAHEAD_HOLD] bot='{}' {} held at {} row {}/{} (old scan would skip to {}) total={}", botName, site,
			waypointTypeName(barrier), barrierIdx + 1, routeLen, wouldSkipTo + 1, s_lookaheadHeld);
	}
}

// #413: the look-ahead skip must not cut an out-and-back spur. 1278's lap walks 519 -> 520 -> 521/522 (the
// cask cells) -> back past 519 to 526; standing near 519, the bot was within 3 tiles of 526 and skipped the
// whole spur (`Look-ahead skip 7 wp(s) (519->526/545)`). A waypoint the bot drifted past lies around it;
// one farther from the bot than the waypoint it is still walking to (floor PATROL_LOOKAHEAD_SPUR_MIN)
// means the route leaves and comes back, so the scan stops there (botla::scan, bot_lookaheadcore.hpp);
// `[LOOKAHEAD_SPUR]` (30 s rate limit, total= cumulative) when that stop held back a skip the old scan made.
// #420 (#413 leftover): the floor was 10, so the spur's own tip was never protected: at the turn-around
// (32851,32501,9), walking to 521 (8 tiles), row 522 was 9 tiles off -- under the floor -- and the scan
// skipped 521/522 to 523 on the way back. The floor is now one past the match distance (3 + 1): any row
// farther than both that and the row being walked to is a detour the route makes on purpose. Offline
// (bot standing on each patrol row, every hunt): 918 -> 793 look-ahead skips (-14 %), 1278 tip 523 -> none.
inline constexpr int32_t PATROL_LOOKAHEAD_SPUR_MIN = 4;
// #425: the spur floor above is a pure distance test and loses to a bot standing between two close rows: round
// 11, 1278's bot at (32856,32500,9) was 3 tiles from the tip row 521 (limit 4) and 4 from 522 (not > 4), so the
// scan skipped both to 523 on the return leg. botla::tipCut (bot_lookaheadcore.hpp) refuses a match whose skip
// would cut an out-and-back spur the bot has not been out to, from the route's own geometry: the skipped row
// farthest from the spur's base (the row behind the cursor nearest the match) reaches more than
// PATROL_LOOKAHEAD_TIP_MARGIN tiles farther from the base than the match does, and the bot is nearer the base
// than that tip. Offline (botnavsim lookahead, 236 patrols, every walkable tile within 5 of each cursor row):
// skips -2.7 % vs #420; on 1278 0 skips over the tip (was 13 + 21 samples). `[LOOKAHEAD_TIP]`.
inline constexpr int32_t PATROL_LOOKAHEAD_TIP_MARGIN = 5;
inline constexpr int32_t PATROL_LOOKAHEAD_TIP_LOOKBACK = 8;
inline uint64_t s_lookaheadSpur = 0;
inline int64_t s_lookaheadSpurLogMs = 0;
inline uint64_t s_lookaheadTip = 0;
inline int64_t s_lookaheadTipLogMs = 0;
// bot guid -> (route length << 32 | cursor) of its last per-bot "Look-ahead kept" castLog: once per cursor, not per tick
inline std::unordered_map<uint32_t, uint64_t> s_lookaheadTipCastKey;
// #430 `pretend_delay` stops (handleActionWaypoint): count, summed pause, `[WP_PRETEND]` 30 s rate limit.
inline uint64_t s_wpPretendTotal = 0;
inline uint64_t s_wpPretendMs = 0;
inline int64_t s_wpPretendLogMs = 0;
inline botla::Kind lookaheadKind(WaypointType t) {
	if (isFloorChangeType(t)) {
		return botla::Kind::FLOOR_CHANGE;
	}
	return isLookaheadBarrierType(t) ? botla::Kind::BARRIER : botla::Kind::PLAIN;
}
// The follower's look-ahead skip (patrol only): r.skipTo = the row to skip to, or -1. One scan, the same the
// offline simulator runs; this wrapper only adds the journal lines (the caller adds the bot's own castLog).
inline botla::Result lookaheadScan(const std::string& botName, const char* site, const Position& at,
                                   const std::vector<Waypoint>& wps, size_t curIdx, int32_t matchDist, int32_t maxAhead) {
	botla::Params prm;
	prm.matchDist = matchDist;
	prm.maxAhead = maxAhead;
	prm.spurMin = PATROL_LOOKAHEAD_SPUR_MIN;
	prm.tipGuard = true;
	prm.tipMargin = PATROL_LOOKAHEAD_TIP_MARGIN;
	prm.tipLookback = PATROL_LOOKAHEAD_TIP_LOOKBACK;
	const botla::Pt bot { at.x, at.y, static_cast<int32_t>(at.z) };
	const auto rowAt = [&wps](size_t i) {
		const auto& w = wps[i];
		return botla::Row { { w.pos.x, w.pos.y, static_cast<int32_t>(w.pos.z) }, lookaheadKind(w.type) };
	};
	const botla::Result r = botla::scan(bot, curIdx, wps.size(), rowAt, prm);
	if (r.heldBarrier >= 0) {
		noteLookaheadHeld(botName, site, wps[static_cast<size_t>(r.heldBarrier)].type, static_cast<size_t>(r.heldBarrier),
			static_cast<size_t>(r.heldWouldSkipTo), wps.size());
	}
	const int64_t now = OTSYS_TIME();
	if (r.spurRow >= 0) {
		++s_lookaheadSpur;
		if (now - s_lookaheadSpurLogMs >= 30000) {
			s_lookaheadSpurLogMs = now;
			botlog::debug("[LOOKAHEAD_SPUR] bot='{}' {} kept wp {}/{}: row {} is {} tiles off (limit {}), old scan would skip to {} total={}",
				botName, site, curIdx + 1, wps.size(), r.spurRow + 1, r.spurDist, r.spurLimit, r.spurWouldSkipTo + 1, s_lookaheadSpur);
		}
	}
	if (r.tipRow >= 0) {
		++s_lookaheadTip;
		if (now - s_lookaheadTipLogMs >= 30000) {
			s_lookaheadTipLogMs = now;
			botlog::debug("[LOOKAHEAD_TIP] bot='{}' {} kept wp {}/{} at ({},{},{}): skip to {} would cut the spur tip row {} "
			                "({} tiles from base row {}, the match {}, the bot {}) -> {} total={}",
				botName, site, curIdx + 1, wps.size(), at.x, at.y, at.z, r.tipWouldSkipTo + 1, r.tipRow + 1, r.tipDist, r.tipBase + 1,
				r.tipMatchDist, r.tipBotDist, r.skipTo >= 0 ? fmt::format("skip to {}", r.skipTo + 1) : std::string("no skip"),
				s_lookaheadTip);
		}
	}
	return r;
}

// Check if stepping from `from` to `to` would change the bot's z-level.
// Covers FLOORCHANGE/TELEPORT tiles AND the height-based ramp/cliff mechanic
// from game.cpp:1576-1605 (internalMoveCreature) that silently changes z when
// walking near tiles with height >= 3.
inline bool wouldChangeZ(const Position& currentPos, const Position& destPos) {
	// 1. FLOORCHANGE / TELEPORT tile check (stairs, holes, teleporters)
	if (isWalkOnFcTile(destPos)) return true;

	// 2. Height-based ramp/cliff mechanic (replicates game.cpp:1576-1605)
	// Only applies to non-diagonal movement in the server code
	bool diag = (currentPos.x != destPos.x && currentPos.y != destPos.y);
	if (!diag) {
		// Try go up: current tile is tall (height >= 3), tile above+forward has ground
		if (currentPos.z != 8) {
			auto curTile = g_game().map.getTile(currentPos);
			if (curTile && curTile->hasHeight(3)) {
				auto aboveTile = g_game().map.getTile(destPos.x, destPos.y, destPos.z - 1);
				if (aboveTile && aboveTile->getGround() && !aboveTile->hasFlag(TILESTATE_BLOCKSOLID)) {
					if (!aboveTile->hasFlag(TILESTATE_FLOORCHANGE)) {
						return true; // server would move bot up
					}
				}
			}
		}
		// Try go down: dest tile has no ground, tile below has height >= 3
		if (currentPos.z != 7 && currentPos.z == destPos.z) {
			auto destTile = g_game().map.getTile(destPos);
			if (!destTile || (!destTile->getGround() && !destTile->hasFlag(TILESTATE_BLOCKSOLID))) {
				auto belowTile = g_game().map.getTile(destPos.x, destPos.y, destPos.z + 1);
				if (belowTile && belowTile->hasHeight(3)) {
					return true; // server would move bot down
				}
			}
		}
	}
	return false;
}

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// Per-bot depot locker wait-before-reroll timer (20-60s after reaching locker)
inline std::unordered_map<uint32_t, int64_t> s_depotLockerRerollTime;

// Per-bot depot dwell walk target (for 20% PZ roam / 10% step outside after reroll)
inline std::unordered_map<uint32_t, Position> s_depotDwellWalkTarget;

inline std::unordered_map<uint32_t, int32_t> s_depotDwellWalkFails;

inline std::unordered_map<uint32_t, int32_t> s_travelFcRecoveryCount;                 // guid → FC recovery attempts

inline std::unordered_map<uint32_t, int64_t> s_travelStartTime;                       // guid → travel start time

inline std::unordered_map<uint32_t, std::string> s_travelDestPOI;                     // guid → "boat"/"carpet" (destination)
// BOT_TRAVEL_ARRIVE_MIX: guid → the POI this journey is heading for once it lands ("depot",
// "temple", "ammo", "north.gate", …). Written ONCE and unconditionally in startTravel, read by
// BOTH the live arrival handler and the hibernated virtual twin.
//
// Why stored rather than rolled at arrival: a bot woken mid-journey must not re-roll and walk
// somewhere its hibernated self was not heading (feedback_live_twin_must_match). Why written in
// startTravel rather than lazily: the VIRTUAL arrived handler does not erase the travel maps
// (bot_tick.cpp, "arrived" branch clears travelPhase/travelDestTownId only), so a lazily-written
// entry would survive a virtual arrival and be read by the NEXT journey — including a hunt
// journey, silently defeating the hunt-forces-depot rule. An unconditional write in startTravel
// makes a stale entry unreachable. Erased everywhere s_travelDestPOI is.
inline std::unordered_map<uint32_t, std::string> s_travelArriveTarget;

inline std::unordered_map<uint32_t, std::string> s_travelSrcPOI;                      // guid → "boat"/"carpet" (source)
// #270: guid → the restored journey's action (restoreTravelJourney), until it sails, arrives or times
// out. Telemetry only: [TRAVEL_RESTORE] result=... closes each entry.
inline std::unordered_map<uint32_t, std::string> s_travelRestored;

// #227: the captain dialogue in doTraveling at_boat. Present only once the bot has greeted a captain
// (walk_to_boat's "hi"): 1 = next says the destination, 2 = next says "yes", 3 = next boards. A bot
// that reaches at_boat any other way (no source dock, a virtual wake) has no entry and boards at once,
// as before. Erased with the other travel maps and at boarding.
inline std::unordered_map<uint32_t, uint8_t> s_travelTalkStep;
// #282: a journey to or from Feyrist is an elemental-shrine crossing (walk_to_shrine -> cross_shrine ->
// walk_from_boat), not a boat. Written by startTravel, read by the live phases and the virtual twin.
struct ShrineCrossing {
	uint32_t fromTown = 0; // the town the crossing starts in (Feyrist, or a portal town)
	uint32_t toTown = 0;   // the town it lands in
	int64_t startedAt = 0; // cross_shrine entry (0 while still walking to the stand)
	uint8_t resumes = 0;   // resumeShrineCrossing re-loads (a wake drops the route)
	bool useBlockedLogged = false; // #296: one [SHRINE_CROSS] use_blocked line per crossing
};
inline std::unordered_map<uint32_t, ShrineCrossing> s_shrineCross;
// #291: a Roshamuul journey (one end Roshamuul, the other Thais; any other town is a leg via Thais).
// Written by startTravel, closed by exactly one [ROSH_TRAVEL] line (landed / crossed / fallback /
// timeout / pz_abort), live or virtual. s_roshArriveMode remembers the mode a bot came in by, so it
// leaves the same way (carpet after a teleport in, Chelop after a sail in).
struct RoshamuulTrip {
	uint8_t mode = 0;      // 1 = temple teleport in / carpet out, 2 = boat both ways
	bool inbound = false;  // Thais -> Roshamuul
	int64_t startedAt = 0;
	std::string why;       // what picked the mode (hunt id / prison / errand target / arrival memory)
};
inline std::unordered_map<uint32_t, RoshamuulTrip> s_roshTrip;
inline std::unordered_map<uint32_t, uint8_t> s_roshArriveMode;
// #282: guid -> the journey's real destination when it runs in two legs: a town with no shrine portal
// boats to the nearest portal town first (and Feyrist crosses to the portal town nearest a portal-less
// destination, then boats on). The first leg's "arrived" starts the second.
inline std::unordered_map<uint32_t, uint32_t> s_travelThenDest;
// #301: guid -> when a fight (doSelfDefense -> COMBAT/FLEEING) interrupted this bot's journey. Written at
// every fight entry (erased when the bot was not travelling), consumed by resumeJourneyAfterFight:
// exitCombat live, and the virtual twin's normalisation of a fight carried into hibernation. Before,
// the fight ended in HUNTING/IDLE and dropped the journey.
inline std::unordered_map<uint32_t, int64_t> s_fightJourney;
// #54: a journey whose source town has no dock walks a recovery route home first (startTravel ->
// findNearestRecoveryRoute). guid -> the journey to pick up again when that route ends; before, the
// route ended in IDLE with travelDestTownId still set and the bot stood there until a reroll cleared
// it (8+ min at Liberty Bay, forever for a pinned or event bot). resumes caps the loop
// (recovery -> journey -> recovery ...). [TRAVEL_RECOVERY] / [TRAVEL_RESUME] after=recovery.
struct TravelAfterRecovery {
	uint32_t dest = 0;
	uint8_t resumes = 0;
	int64_t since = 0;
};
inline std::unordered_map<uint32_t, TravelAfterRecovery> s_travelAfterRecovery;
inline constexpr uint8_t TRAVEL_RECOVERY_MAX_RESUMES = 2;
// #54 watchdog: guid -> since when an awake bot stands IDLE/DWELLING with a journey still set
// (travelDestTownId != 0) outside a fight. After TRAVEL_STALL_MS the journey is resumed (or cleared
// when it cannot be) and [TRAVEL_STALL] is logged. Closed-loop signal: [TRAVEL_STALL] should stay
// at 0; every line names a path that drops a journey without ending it.
inline std::unordered_map<uint32_t, int64_t> s_travelStallSince;
inline std::unordered_map<uint32_t, uint8_t> s_travelStallFires;
inline uint64_t s_travelStallTotal = 0;
inline uint64_t s_travelResumeAfterRecoveryTotal = 0;
inline constexpr int64_t TRAVEL_STALL_MS = 60 * 1000;
// #301: guid -> since when a journey resumed after a fight waits for its PZ lock to clear (doTraveling),
// instead of the pz_abort a fresh lock gets. Bounded by pzLocked + 30 s, then the pz_abort runs.
inline std::unordered_map<uint32_t, int64_t> s_journeyPzHold;
// #301: [TRAVEL_STATE_LOST] -- a travelling bot reached the travel handler with no journey clock, so
// something outside the journey's own ends erased its travel maps (the COMBAT status text did).
inline uint64_t s_travelStateLostCount = 0;
inline int64_t s_travelStateLostLastLogMs = 0;

inline std::unordered_map<uint32_t, Position> s_lastRouteEndPos;                      // guid → last waypoint of completed route

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// s_partyLeaderId and the party-hunt session maps are in bot_engine_impl.hpp.
inline std::unordered_map<uint32_t, Position> s_lastLeaderPos;        // guid → last known leader pos

inline std::unordered_map<uint32_t, int64_t>  s_lastPartyHealTime;   // guid → druid party heal cooldown


inline std::unordered_map<uint32_t, bool>     s_partyWasInactive;    // guid → was inactive before party

inline std::unordered_map<uint32_t, bool>     s_partyPrevSecureMode; // guid → previous secureMode state

inline constexpr int32_t PARTY_LEASH_DIST = 7;      // max Chebyshev dist from leader while chasing

inline constexpr int32_t PARTY_TELEPORT_DIST = 15;   // teleport to leader if further

inline constexpr int32_t PARTY_FOLLOW_DIST = 2;      // stay within this dist of leader

inline constexpr uint8_t PARTY_ROLE_TANK       = 1;  // EK — leads, tanks, challenges

inline constexpr uint8_t PARTY_ROLE_HEALER     = 2;  // ED — heals EK + party, offensive when safe

inline constexpr uint8_t PARTY_ROLE_DPS_MAGE   = 3;  // MS — AoE damage, SD runes

inline constexpr uint8_t PARTY_ROLE_DPS_RANGED = 4;  // RP — ranged DPS, holy AoE

inline constexpr uint8_t PARTY_ROLE_MONK       = 5;  // MK — melee DPS on the leader's target, harmony heals, party buffs (#197)

inline std::unordered_map<uint32_t, uint32_t> s_botToPartyHunt;                   // guid → partyHuntId (reverse)

inline uint32_t s_nextPartyHuntId = 1;

// #491: a failed solo hunt pick at or above this level (no free solo spawn) tries a party hunt before
// the fallback dwell (bot_tick.cpp, the reroll HUNT bin). `[HUNT_FALLBACK]` per formed party; counters
// are cumulative since engine load.
inline constexpr int32_t HUNT_PARTY_FALLBACK_MIN_LEVEL = 450;
inline uint64_t s_huntFallbackTry = 0;
inline uint64_t s_huntFallbackOk = 0;

// Party hunt constants
inline constexpr int32_t PARTY_HUNT_MIN_LEVEL = 80;            // min level to INITIATE a party hunt (any vocation)

// ROUND2 E: party hunts are open to all vocations and the leader is ELECTED (EK > RP > initiator),
// so the script-level tolerance can no longer assume an EK tank is soaking the spawn. The x3 value
// was calibrated for EK-led parties (tank + healer + DPS); applying it to a mage-led party -- which
// by construction has no tank at all -- is the lethal case. Expressed as num/den integers to keep
// the comparison in integer math.
struct PartyLevelTolerance { int32_t num; int32_t den; };
inline constexpr PartyLevelTolerance partyLevelToleranceFor(uint8_t leaderBaseVoc) {
	switch (leaderBaseVoc) {
		case 4: return { 3, 1 };   // EK leads: tank + full support, the calibrated value
		case 3: return { 2, 1 };   // RP leads: can hold a front line, but no exeta and no EK HP pool
		case BOT_BASE_VOC_MONK: return { 2, 1 }; // #197 MK leads: 1.28 mitigation + harmony heals, no exeta
		default: return { 3, 2 };  // MS/ED leads: no tank in the party at all
	}
}

// #239: the values above are calibrated for the leader's FULL support set — the most supports the
// election allows under that leader (EK: every other vocation; MK: RP+ED+MS; RP: ED+MS; MS/ED: the
// other mage). Since rosters are now rolled at 2-5, an EK+RP duo must not get the x3 of a
// five-man EK party. Interpolate linearly: tol(s) = 1 + (base-1) * s / maxSupports, so a full set
// keeps the calibrated value exactly (an ED+MS duo stays x1.5) and fewer supports earn less.
inline constexpr PartyLevelTolerance partyLevelToleranceScaled(uint8_t leaderBaseVoc, uint32_t supports, bool monkSlot) {
	const PartyLevelTolerance base = partyLevelToleranceFor(leaderBaseVoc);
	uint32_t maxSupports = 1;                                     // MS/ED lead: the other mage
	switch (leaderBaseVoc) {
		case 4: maxSupports = monkSlot ? 4 : 3; break;            // EK lead: every other vocation
		case BOT_BASE_VOC_MONK: maxSupports = 3; break;           // MK lead: RP + ED + MS
		case 3: maxSupports = 2; break;                           // RP lead: ED + MS
		default: break;
	}
	if (supports >= maxSupports) {
		return base;
	}
	const int32_t s = static_cast<int32_t>(supports), m = static_cast<int32_t>(maxSupports);
	return { base.den * m + (base.num - base.den) * s, base.den * m };
}

inline constexpr int32_t PARTY_HUNT_HEALER_HP_THRESHOLD = 80;  // heal EK when below 80% HP

inline constexpr int32_t PARTY_HUNT_HEALER_SELF_THRESHOLD = 60; // ED self-heal at 60%

inline constexpr int32_t PARTY_HUNT_SUPPORT_FOLLOW_DIST = 3;   // support bots stay ~3 tiles from EK

inline constexpr int32_t PARTY_HUNT_SUPPORT_TELEPORT_DIST = 12; // teleport if >12 tiles from EK (rare safety net)

// ============================================================================
// BOT_PARTY_INVITE_RENDEZVOUS — one assembly machine, two kinds
//
// A party assembles by TRAVELLING rather than by teleporting. BOT_LED_HUNT is the
// reviewed BOT_PARTY_RENDEZVOUS design (leader holds where it stands, members wind
// down gracefully and converge, a barrier starts the hunt). HUMAN_LED serves /party,
// /cavebot party and click-invite: no hold and no barrier, because the leader is a
// human who is already playing — each member converges independently.
//
// The two kinds differ in ONE load-bearing way beyond the barrier: when they join the
// Canary party. HUMAN_LED joins at commit time, because the human is watching the party
// list AND because reclaimStaleCanaryParty refuses any party containing a real player,
// which makes an assembling human-led party sweep-proof. BOT_LED_HUNT must wait until
// ARRIVED — an all-bot party mid-assembly matches sweepStaleCanaryParties' staleness
// predicate exactly (active bot, no partyHuntId membership marker, state != PARTY) and
// would be reclaimed out from under the assembly.
// ============================================================================
// A member already this close to the anchor on the same floor just walks; anything further is
// staged off-screen near the leader first. Deliberately generous: a genuine town-scale walk
// reads as natural, while a cross-world trip nobody can watch is pure waiting.
inline constexpr int32_t ASSEMBLY_WALK_FROM_DIST = 40;
// Same value chooseWakePosition uses for its own off-screen test (it keeps a function-local
// copy): expand the viewport box by 2 so a bot is not placed one tile past the edge, where an
// observer stepping toward it would reveal the pop-in on the very next tick.
inline constexpr int ASSEMBLY_OFFSCREEN_MARGIN = 2;
// Hard post-condition on a staging tile: a vetted result further than this from the leader is
// REJECTED rather than used. Without it a safety-vet that relocates can silently strand the
// recruit — observed live at 873-1146 tiles, which then became a cross-world walk.
inline constexpr int32_t ASSEMBLY_STAGE_MAX_DIST = 25;
// #194: a staging tile must also be REACHABLE — the member walks from it to the leader with the
// engine A* (botTraceLegPath, bot pool) in at most this many steps. Straight-line distance said
// nothing about walls: a tile 10 tiles away across a building wall was accepted and the member
// could never path in. ~2x the outer ring is "walks around a block", not "crosses the town".
inline constexpr int32_t ASSEMBLY_STAGE_MAX_PATH = 50;
// Bound on A* runs per pick (each is up to the 4096-node bot pool). Picks are rare (one per
// recruited member), and most candidates are rejected by the cheap visibility/vet tests first.
inline constexpr int32_t ASSEMBLY_STAGE_MAX_PATH_CHECKS = 24;

enum class RvKind : uint8_t { BOT_LED_HUNT, HUMAN_LED };
enum class RvPhase : uint8_t { FINISHING, TRAVELLING, WALKING_IN, ARRIVED, FAILED };

struct RvMember {
	uint32_t guid = 0;
	RvPhase phase = RvPhase::FINISHING;
	int64_t phaseSinceMs = 0;
	int64_t travelSinceMs = 0;    // TRAVELLING entry — the maxMs budget clock
	uint8_t role = 0;             // BOT_LED_HUNT only
	bool wasHibernated = false;
	bool canaryJoined = false;    // HUMAN_LED: joined at commit, before ARRIVED
};

struct PartyAssembly {
	uint32_t assemblyId = 0;
	RvKind kind = RvKind::BOT_LED_HUNT;
	uint32_t partyHuntId = 0;      // BOT_LED_HUNT only (0 for HUMAN_LED)
	uint32_t leaderGuid = 0;       // BOT_LED_HUNT: the bot leader's guid
	uint32_t leaderCreatureId = 0; // HUMAN_LED: the human's creature id
	uint32_t anchorTownId = 0;
	Position anchor {};            // leader's live position, refreshed every supervisor pass
	int64_t startedMs = 0;
	std::vector<RvMember> members;
};
inline std::unordered_map<uint32_t /*assemblyId*/, PartyAssembly> s_partyAssembly;
inline std::unordered_map<uint32_t /*guid*/, uint32_t /*assemblyId*/> s_rvMember;
inline uint32_t s_nextAssemblyId = 1;

// Invite acceptance. ACCEPT_WAIT = the human-like pause before answering; HOLDING = the bot
// was mid-fight (or mid-death) when the invite landed and finishes that first.
enum class InvitePhase : uint8_t { ACCEPT_WAIT, HOLDING };
struct PendingInvite {
	uint32_t inviterCreatureId = 0;
	InvitePhase phase = InvitePhase::ACCEPT_WAIT;
	int64_t detectedMs = 0;
	int64_t actAtMs = 0;        // accept time (ACCEPT_WAIT) or hold deadline (HOLDING)
	int64_t lastHoldLogMs = 0;  // rate-limits the [PINVITE] hold line to 10s
};
inline std::unordered_map<uint32_t /*botGuid*/, PendingInvite> s_pendingInvites;
inline int64_t s_lastInvitePollMs = 0;

// Ex-party members that were NEVER logged in before being conscripted. findBotsForParty ranks
// !active bots highest (tier 1), and hibernated bots keep active=true, so without this the
// logged-in population would ratchet upward with every party. When the ordinary hibernation
// rules come for one of these, hibernateBot routes it to deactivateBot instead — same result
// from the world's point of view, but countActiveBots() recovers.
inline std::unordered_set<uint32_t> s_reclaimToInactive;

// Guids in an `invitebot` debug party. An all-bot party has no real player to shield it, so
// sweepStaleCanaryParties would reclaim the test party mid-test; this set exempts it.
inline std::unordered_map<uint32_t /*guid*/, int64_t /*expiresMs*/> s_inviteDebugKeepAlive;

// [PINVITE]/[PARTYRV] counters, dumped on the existing 60s cadence.
struct PartyRvStats {
	uint32_t detected = 0, accepted = 0, declinedPartyHunt = 0, declinedHoldExpired = 0;
	uint32_t declinedAssembling = 0, staleCleared = 0;
	uint32_t asmStarted = 0, asmWalked = 0, asmTeleFallback = 0, asmFinalizedVirtual = 0;
	uint64_t assembleMsTotal = 0; uint32_t assembleCount = 0;
	uint32_t pvpAssistEngagements = 0; // party joined the leader's PvP fight
	uint32_t asmStaged = 0;            // staged off-screen near the leader instead of travelling
};
inline PartyRvStats s_prv;

// Axis-aware "visible-area" leash — the client viewport is X=8 / Y=6 (MAP_MAX_CLIENT_VIEW_PORT_*),
// so a single Chebyshev leash of 7 still allows dy=7 = OFF the leader's screen vertically (confirmed
// live: ED support drifted to dy=7 on Nightmare Isles). Keep supports comfortably on the leader's
// screen on BOTH axes with a 1-tile margin inside the viewport. This is the SOFT constraint enforced
// by walking/repositioning; the Chebyshev-12 teleport above is the hard snap-back safety net.
inline constexpr int32_t PARTY_HUNT_VIEWPORT_LEASH_X = 7;

inline constexpr int32_t PARTY_HUNT_VIEWPORT_LEASH_Y = 5;

// True if `from` is inside the leader's client viewport (with margin) — i.e. on the cast viewer's screen.
inline bool withinViewportLeash(const Position& from, const Position& leaderPos) {
	return std::abs(static_cast<int32_t>(from.x) - static_cast<int32_t>(leaderPos.x)) <= PARTY_HUNT_VIEWPORT_LEASH_X
		&& std::abs(static_cast<int32_t>(from.y) - static_cast<int32_t>(leaderPos.y)) <= PARTY_HUNT_VIEWPORT_LEASH_Y;
}

// P5: a support's standing tile must be within the viewport leash AND have a CLEAR SHOT to the EK
// (no wall between). isSightClear is the SAME engine LOS primitive AreaCombat::getList() uses to
// decide which tiles a great-fireball/avalanche rune actually hits (combat.cpp:2153) — so "within
// leader shot" == "could land a spell on the EK's tile". Reuses existing functionality, no new LOS.
// Caller must ensure `from` and `leaderPos` are same-z (true at the retreat/AoE sites).
inline bool withinLeaderShot(const Position& from, const Position& leaderPos) {
	return withinViewportLeash(from, leaderPos)
		&& g_game().map.isSightClear(from, leaderPos, true);
}

// Target for a bot in a HUMAN-led party. Strict two-level priority, per the user's rule:
//   1. the human leader's own target (monster, same floor as the member, within leash of human)
//   2. else a monster ADJACENT to the human (Chebyshev 1) - i.e. physically attacking them
//   3. else nothing. A human-led party does not pick its own fights.
// Never PvPs. Re-evaluated every tick, so it follows the human's target changes immediately.
inline std::shared_ptr<Creature> pickEkTankTarget(const std::shared_ptr<Player>& ekPlayer,
	const std::shared_ptr<Player>& humanLeader) {
	if (!ekPlayer || !humanLeader) return nullptr;
	const Position ekPos = ekPlayer->getPosition();
	const Position humanPos = humanLeader->getPosition();
	auto cheb = [](const Position& a, const Position& b) {
		return std::max(std::abs(static_cast<int32_t>(a.x) - static_cast<int32_t>(b.x)),
			std::abs(static_cast<int32_t>(a.y) - static_cast<int32_t>(b.y)));
	};
	// Never turn on our own side. The leader can misclick one of its own bots, and a mirrored
	// target propagates to every member — so a single stray click would have the whole party
	// beating one of its own. isPartner covers members; the leader and self are explicit.
	auto friendlyFire = [&](const std::shared_ptr<Creature>& c) -> bool {
		if (!c) return true;
		if (c->getID() == ekPlayer->getID() || c->getID() == humanLeader->getID()) return true;
		if (auto cp = c->getPlayer()) {
			if (humanLeader->isPartner(cp) || ekPlayer->isPartner(cp)) return true;
		}
		return false;
	};

	// Primary: the leader's explicit target, same floor as the member, within leash of the leader.
	// PLAYERS AND BOTS QUALIFY, not just monsters: if the leader targets or attacks someone, the
	// party joins in. Previously this was monster-only, so a leader in PvP fought alone.
	// #91 follow-up: a PLAYER qualifies only when it is fighting our side (defence, never aggression).
	auto hostileToUs = [&](const std::shared_ptr<Creature>& c) -> bool {
		const auto cp = c ? c->getPlayer() : nullptr;
		if (!cp) return true; // monsters are always fair game
		const auto at = cp->getAttackedCreature();
		if (!at) return false;
		if (at == humanLeader || at == ekPlayer) return true;
		const auto ap = at->getPlayer();
		return ap && (humanLeader->isPartner(ap) || ekPlayer->isPartner(ap));
	};
	if (auto ht = humanLeader->getAttackedCreature();
		ht && ht->getHealth() > 0 && !ht->isRemoved() && !friendlyFire(ht) && hostileToUs(ht)
		&& ht->getPosition().z == ekPos.z && cheb(ht->getPosition(), humanPos) <= PARTY_LEASH_DIST) {
		return ht;
	}

	// PvP assist fallback: somebody is ATTACKING the leader. Wider than the monster rule below
	// (which demands Chebyshev 1) but still bounded to the leash box, so a mage shelling from 5
	// tiles is answered while an 8-tile sniper is not — deliberately not a griefing radar.
	{
		auto specs = Spectators().find<Creature>(humanPos, false,
			PARTY_LEASH_DIST, PARTY_LEASH_DIST, PARTY_LEASH_DIST, PARTY_LEASH_DIST);
		std::shared_ptr<Creature> bestAtk;
		uint32_t bestAtkId = 0xFFFFFFFFu;
		for (const auto& s : specs) {
			if (!s || s->isRemoved() || s->getHealth() <= 0) continue;
			if (!s->getPlayer()) continue;                 // monsters use the adjacency rule below
			if (friendlyFire(s)) continue;
			if (s->getPosition().z != ekPos.z) continue;
			if (s->getAttackedCreature() != humanLeader) continue;
			if (s->getID() < bestAtkId) { bestAtkId = s->getID(); bestAtk = s; }
		}
		if (bestAtk) return bestAtk;
	}
	// Fallback (user rule, 2026-08-10): ONLY a monster physically on top of the human — Chebyshev
	// distance exactly 1, i.e. one of the 8 adjacent tiles including diagonals. The old fallback
	// was "nearest monster to the EK within PARTY_LEASH_DIST (7) of the human", which is what made
	// a human-led party engage everything on screen whenever the human had no target of its own.
	// The whole party inherits this choice: the ED/MS/RP role fns mirror the EK's target, so
	// narrowing it here is the single change that fixes all of them.
	//
	// Adjacency is deliberately the ONLY test — we do NOT additionally require the monster to have
	// the human as its attacked creature. In a spawn the human is usually the only real player on
	// screen, so nearly every aggroed monster targets them; "targets the human at any range" would
	// degenerate straight back to "attack everything in leash". Conversely a monster standing
	// beside the human while chewing on a bot is still a physical threat to the human and can
	// retarget on any tick (exeta res makes monster targets deliberately unstable).
	//
	// Tie-break is lowest creature ID, NOT nearest-to-self: it is member-independent, so every
	// member that consults this helper focus-fires the SAME monster instead of each picking its
	// own nearest one.
	//
	// NOTE (deliberate override): P7's `2c281db4d` chose the nearest-monster fallback so the EK
	// would roll onto the next monster after a kill and clear a spawn unattended. That is the
	// behaviour being removed here, at the user's explicit request. Autonomous bot-led hunts are
	// unaffected — they acquire targets through scanAndAttackMonster in doHuntPatrol, and this
	// helper has exactly one caller, the human-led EK branch of doPartyFollow.
	auto specs = Spectators().find<Monster>(humanPos, false, 1, 1, 1, 1);
	std::shared_ptr<Creature> best;
	uint32_t bestId = 0xFFFFFFFFu;
	for (const auto& s : specs) {
		if (s->isRemoved() || s->getHealth() <= 0) continue;
		if (s->getPosition().z != ekPos.z) continue;
		if (friendlyFire(s)) continue;
		if (cheb(s->getPosition(), humanPos) != 1) continue; // belt-and-braces on the spectator box
		if (s->getID() < bestId) {
			bestId = s->getID();
			best = s;
		}
	}
	return best;
}

inline constexpr int64_t PARTY_HUNT_TIME_MIN = 7200;           // 2 hours min (seconds)

inline constexpr int64_t PARTY_HUNT_TIME_MAX = 10800;          // 3 hours max (seconds)

inline constexpr int32_t PARTY_HUNT_AOE_EVAL_RADIUS = 5;       // tiles to check for AoE reposition

// Party hunt follower z-change delay: per-follower detection (immune to tick processing order)
inline std::unordered_map<uint32_t, uint8_t>  s_followerLastLeaderZ;     // follower guid → last seen leader z

inline std::unordered_map<uint32_t, int64_t>  s_followerZChangeDetected; // follower guid → when follower first saw z-diff

// P2 (rapid-stairs robustness): unified separation timer. The old z-equality reset zeroed the
// teleport delay whenever the leader's z momentarily matched the follower's (rapid down-then-up
// stair-hop) → the teleport never fired and the follower was stranded. We instead track WHEN the
// follower first became "separated" (different z, OR same z but beyond the follow band) and clear it
// only on TRUE co-location — so a transient z-bounce no longer resets progress.
inline std::unordered_map<uint32_t, int64_t>  s_followerSeparatedSince;     // follower guid → when separation began

inline std::unordered_map<uint32_t, int64_t>  s_partyFollowTeleportCooldown; // follower guid → earliest next teleport

inline std::unordered_map<uint32_t, uint8_t>  s_followerLastTeleLeaderZ;     // follower guid → leader z at our last teleport

inline std::unordered_map<uint32_t, int64_t>  s_followerLeaderZStamp;        // follower guid → when leader last changed z (active-hop detection)

inline constexpr int64_t PARTY_FOLLOW_Z_SETTLE_MS    = 1500; // separation must persist this long before teleport (user: 1.5s)

inline constexpr int64_t PARTY_FOLLOW_TELE_COOLDOWN_MS = 3000; // min gap between teleports (stationary-leader bounce → no spam/freeze)

inline constexpr int64_t PARTY_FOLLOW_TELE_MIN_GAP_MS  = 500;  // hard-min gap even when a genuine NEW leader floor-change bypasses the cooldown

inline constexpr int64_t PARTY_FOLLOW_Z_HOP_WINDOW_MS  = 1200; // leader counts as "actively hopping" within this window of a z-change → transient co-location does NOT clear the separation timer

// Party-follow teleport de-collision: tiles chosen by chooseSafePartyFollowPos this tick.
// Cleared once per tick() (tick top) — bounds multiple same-party supports teleporting in
// one tick to distinct tiles, without ever touching burstReservedTiles_ (whose lifecycle is
// the wake burst, cleared only by beginWakeBurst). Per-tick scope → never grows unbounded.
inline std::unordered_set<uint64_t> s_partyFollowReservedThisTick;

// P8 walk-fight guard: set by doPartyHunt when the role fn (AoE reposition) queued a walk this tick;
// CONSUMED (erased) by followPartyHuntLeader, which then skips its cohesion-walk logic so it never
// stomps the role fn's walk. Consume-once semantics → no cross-tick/cross-party staleness.
inline std::unordered_set<uint32_t> s_roleWalkedThisTick;

// P8 inc2: sticky cardinal formation slot. Per-support EK-relative offset (cardinal preferred, diagonal
// fallback) so supports HOLD a stable position aligned with the EK instead of wandering. Re-rolled at
// most every PARTY_FORMATION_REROLL_MS, or when the slot becomes invalid. s_partyFormationClaims is a
// per-tick set (cleared with s_partyFollowReservedThisTick) of packed (partyHuntId, offset) so ED & MS
// never claim the same slot.
inline std::unordered_map<uint32_t, std::pair<int8_t, int8_t>> s_partyFormationOffset;

inline std::unordered_map<uint32_t, int64_t> s_lastSlotRollMs;

inline std::unordered_set<uint64_t> s_partyFormationClaims;

inline constexpr int64_t PARTY_FORMATION_REROLL_MS = 3000;

// ============================================================================
// BOT_PARTY_TRAIL_FOLLOW — leader breadcrumb trail state
// (implementation_plans/BOT_PARTY_TRAIL_FOLLOW.md)
//
// All engine-local and declared `inline` — NEVER `static` at file scope here: a
// `static` compiles fine and then gives each of the 15 engine TUs its OWN copy,
// silently forking the trail. No BotState / bot_engine_interface.hpp change.
// ============================================================================

enum class TrailNodeKind : uint8_t { STEP = 0, ZHOP = 1, JUMP = 2 };

// Each node is self-contained: prePos = leader position at sample N-1, postPos = at sample N.
// The redundancy with the previous node's postPos is deliberate — the ZHOP executor needs both
// endpoints without walking the deque, and pruning can never orphan a hop's "from" tile.
struct TrailNode {
	uint32_t seq = 0; // monotonic, never reused (contiguous: pruning only pops the front)
	TrailNodeKind kind = TrailNodeKind::STEP;
	Position prePos {}; // "P" — where the leader stood before this transition
	Position postPos {}; // "L" — where it ended up
	int64_t recordedAtMs = 0;
	bool portalResolved = false; // ZHOP only; false => synthetic INFERRED replay
	botnav::ZPortal portal {}; // ZHOP only: the mechanism the leader used
	// #515 round 3, JUMP only: the tile the leader stepped ONTO to be teleported (a map Teleport
	// item next to prePos whose destination is the landing, else the neighbour of prePos toward
	// the landing). Followers replay the jump by stepping on it. x == 0: unknown.
	Position departPos {};
	bool departConfirmed = false; // departPos holds a Teleport item that lands next to postPos
};

struct LeaderTrail {
	std::deque<TrailNode> nodes; // capped at trailCfg_.maxNodes
	uint32_t nextSeq = 1;
	Position lastPos {};
	int64_t lastRecordMs = 0;
};

// Demand registry: followers register their leader here each time they run (10s TTL); the
// recorder at the top of tick() samples every wanted leader at full engine cadence (200ms),
// independent of the leader's own isTickDue phase — sampling inside processBot would drop to
// 400ms (TICK_FREQ_WALKING) and miss steps.
struct TrailWant {
	uint32_t botGuid = 0; // last registrant (diagnostic only)
	uint32_t creatureId = 0; // leader's creature id, for the tick-top lookup
	int64_t expiresMs = 0;
};

inline std::unordered_map<uint32_t /*leaderGuid*/, LeaderTrail> s_leaderTrail;
inline std::unordered_map<uint32_t /*leaderGuid*/, TrailWant> s_trailWanted;
inline constexpr int64_t TRAIL_WANT_TTL_MS = 10000;

// Per-follower cursor into its leader's trail (leader at node 40, ED at 36, MS at 28).
struct FollowerCursor {
	uint32_t leaderGuid = 0;
	uint32_t seq = 0; // next trail node to reach
	int64_t startedMs = 0;
	int64_t lastProgressMs = 0; // cursor advanced OR distance-to-node shrank
	int32_t lastDist = 0;
	uint8_t zhopAttempts = 0;
	int64_t jumpWaitUntilMs = 0; // JUMP grace: stand on the pre-jump tile, see if the map teleports us
	uint8_t jumpStepTries = 0; // #515 r3: steps taken onto the JUMP's departure tile (0 = not yet)
	// ROUND2 A3: per-follower cosmetic stagger before starting an FC session, so N followers
	// eligible on the same tick do not all issue startFloorChange in that tick. Replaces the old
	// EXCLUSIVE 3s portal claim, which serialized the whole party through one transition.
	int64_t zhopStartAfterMs = 0;
};
inline std::unordered_map<uint32_t /*followerGuid*/, FollowerCursor> s_followerCursor;

// ZHOP executor session. portalResolved is copied from the trail node at session start and
// gates the fcGiveUpOnPlannedTrans blacklist-skip: only a hop with a confirmed mechanism
// behind it (curated waypoint type or portal-graph match) may skip the quarantine — a
// synthetic INFERRED guess matched nothing, so its repeated failures are exactly the signal
// zBlacklistPortal exists to record.
struct FollowerZHopSession {
	uint32_t leaderGuid = 0;
	uint32_t nodeSeq = 0;
	Position expectedPre {}; // "P"
	Position expectedLanding {}; // "L" — its z is the hard success gate
	int64_t startedAtMs = 0;
	uint8_t attempts = 0;
	bool portalResolved = false;
};
inline std::unordered_map<uint32_t /*followerGuid*/, FollowerZHopSession> s_followerZHopSession;


// Five-way executor result, NOT a bool: DECLINED_FAR ("the STEP walker will close this gap")
// must never be conflated with GIVE_UP ("count this against the teleport watchdog").
enum class TrailZHopResult : uint8_t {
	IN_PROGRESS = 0, // FC session started/running — handleFloorChange owns the next ticks
	APPROACHING = 1, // walking the last 3-6 tiles to P, or waiting out another bot's claim
	SUCCEEDED = 2, // bot.currentPos.z == node.postPos.z — advance the cursor
	DECLINED_FAR = 3, // >6 tiles from P — not the executor's job
	GIVE_UP = 4, // attempts exhausted / cannot stage — hand off to the teleport watchdog
};

// Two full FC sessions per node on top of the FC machine's own internal retry ladder, then
// GIVE_UP (the teleport watchdog takes over, cursor NOT advanced). This cap is what replaces
// zBlacklistPortal's anti-livelock role for party replays — the executor never blacklists a
// RESOLVED portal the leader traversed seconds ago (s_zPortalBlacklist is engine-wide for 10
// minutes; poisoning it would reroute every bot on the server). Do NOT remove this cap.
inline constexpr uint8_t ZHOP_MAX_SESSION_ATTEMPTS = 2;

// Soft claim on a portal tile so 3-4 supports don't lunge at the same ladder in one tick.
// The 3s expiry is deliberately a hardcoded constant, NOT a config key: it is a
// collision-avoidance detail with no operational reason to tune, and it must stay far below
// the FC session budget. A claimed portal yields APPROACHING (wait a tick, don't burn an
// attempt); the claim expires, so it cannot deadlock.

// Bounded leader wait: leaderGuid -> when the current hold started. Cleaned in
// dissolvePartyHunt only (shared, leader-keyed — same lifetime as s_leaderTrail).
inline std::unordered_map<uint32_t /*leaderGuid*/, int64_t> s_partyWaitStartMs;

// Config cache, refreshed on the existing 5s cadence in refreshLivenessCfgIfStale — no
// g_configManager().getNumber() on a hot path.
struct PartyTrailCfg {
	bool enable = false;
	bool humanLead = true;
	int32_t stuckMs = 30000;
	int32_t maxLagTiles = 40;
	int32_t maxNodes = 256;
	int32_t horizon = 10;
	int32_t maxAgeMs = 15000;
	int32_t waitDist = 20;
	int32_t waitMaxMs = 20000;
	int32_t maxPartyPct = 20; // BOT_PARTY_CAP: max pct of logged-in bots party-bound; 0 = uncapped
	// BOT_PARTY_INVITE_RENDEZVOUS: human-led start-walking threshold. NOT
	// PARTY_HUNT_SUPPORT_FOLLOW_DIST (3) — that is the trail's arrival/retire ring.
	int32_t followDist = PARTY_FOLLOW_DIST;
};
inline PartyTrailCfg trailCfg_;

// BOT_PARTY_INVITE_RENDEZVOUS config caches, refreshed on the same 5s cadence as trailCfg_.
struct PartyInviteCfg {
	bool enable = false;
	int32_t pollMs = 1000;
	int32_t acceptMinMs = 1500;
	int32_t acceptMaxMs = 4500;
	int32_t holdMaxMs = 30000;
};
inline PartyInviteCfg inviteCfg_;

// ============================================================================
// BOT_CORPSE_LOOT — a hunting bot opens the corpses it killed so the client's
// "this corpse can be looted" highlight goes away.
//
// The highlight is Container::m_lootHighlightActive (container.hpp), read by
// exactly ONE place in the whole tree — Container::getSpecialCategory — and
// pushed to clients by ProtocolGame::AddItem. Clearing it is a single call,
// clearLootHighlight(nullptr), which is byte-for-byte what stock canary does
// when a real player opens a corpse (lua/creature/actions.cpp:376). The nullptr
// matters: with a player argument the update goes only to that player, and bots
// are clientless, so passing the bot would send nothing to a watching human.
//
// THE 10-SECOND PROBLEM, which shapes everything below. Item::setID strips
// CORPSEOWNER on every decay stage while the highlight flag survives, so 746 of
// 802 monster corpse types become highlighted for EVERY player 10 seconds after
// the kill and stay lit for the next 300-600s. That is both why the feature is
// worth having and why the census cannot sit behind the combat gate: in a dense
// spawn huntTargetId is set almost continuously, and a ranged bot's corpses are
// never adjacent, so a claim captured only between fights would never happen and
// every ranged kill would leak. Hence three passes:
//   census        — every tick, combat included, no pathfinding, claims corpses
//                   while CORPSEOWNER still identifies them as ours
//   open-adjacent — every tick, combat included, no movement
//   walk-and-open — only between fights, budgeted, blacklists what it cannot reach
// ============================================================================
inline constexpr int32_t LOOT_STEP_MS      = 400; // min gap between goTo calls for one corpse
inline constexpr uint8_t LOOT_MAX_FAILS    = 3;   // path failures before a corpse is blacklisted
inline constexpr size_t  LOOT_CLAIM_CAP    = 32;  // dense spawns mint corpses fast
inline constexpr size_t  LOOT_BLOCK_CAP    = 16;
inline constexpr int64_t LOOT_OBS_CACHE_MS = 500;
// Mid-fight WALKING was tried, measured and withdrawn; see section 7c of the plan doc.
// What continues during a fight is the census (so a ranged bot's kills stay claimable
// past the 10s CORPSEOWNER strip) and the adjacent open (zero movement). Only the
// detour is gated off, because it had no arbiter against chaseTarget — for a melee bot
// keep_distance is 0, so there was nothing to arbitrate with at all, and the EK simply
// alternated between walking to a corpse and walking back to its target.

// Config cache, refreshed on the existing 5s cadence in refreshLivenessCfgIfStale.
struct CorpseLootCfg {
	bool enable = false;
	bool walk = true;
	bool team = true; // In a team hunt of bots everybody opens bodies (bot_partyloot.cpp)
	bool publicCleanup = true;
	int32_t radius = 7;
	int32_t windowMs = 20000;
	int32_t scanMs = 750;
	int32_t maxWalkMs = 4000;
	int32_t delayMinMs = 300, delayMaxMs = 800;
};
inline CorpseLootCfg lootCfg_;

// Per-bot loot state. A side table, NOT BotState: BotState lives in
// bot_engine_interface.hpp (the ABI boundary), so a field there would force a full
// rebuild for every future tweak. Same shape as FishingRun and the roam session.
struct LootRun {
	// --- walk pass ---
	std::weak_ptr<Container> corpse;
	Position pos;
	int64_t deadlineMs = 0, nextStepMs = 0;
	uint8_t fails = 0;
	bool hasTarget = false;
	// --- adjacent pass: one pending corpse + its human pause ---
	std::weak_ptr<Container> adjPending;
	Position adjPendingPos;
	int64_t adjOpenAtMs = 0;
	// --- census ---
	int64_t lastCensusMs = 0;
	int64_t windowUntilMs = 0;  // refreshed on OPEN, never on scan (see tickCorpseWalk)
	std::vector<std::pair<std::weak_ptr<Container>, Position>> candidates;
	// Identity keys, never positions: monsters respawn on fixed spawn tiles, so a
	// position key would suppress every future corpse there for the whole hunt.
	// A stored weak_ptr pins the control block, so address reuse cannot alias a live
	// entry and lock() == candidate is a sound comparison. No time expiry: an identity
	// entry cannot collide with a future corpse, and a short expiry would only make a
	// blacklisted corpse get re-walked ~20 times over its 10-minute life.
	std::vector<std::weak_ptr<Container>> claimed;
	std::vector<std::weak_ptr<Container>> blocked;
	// Dedicated real-player-on-screen cache for public cleanup. NOT botWalkObserved:
	// that one skips the bot itself and counts cast-watched bots, and a cast viewer
	// cannot own a corpse, so it is wrong in both directions for this purpose.
	int64_t obsCacheMs = 0;
	bool obsCache = false;
	// Set when a walk run reaches its corpse, so the adjacent pass — which is the only
	// thing that ever actually opens anything — can attribute the open to the walk.
	// Without this `openedWalk` is unreachable and the counters cannot answer the one
	// question that matters: does the walk pass ever deliver a bot to a corpse?
	std::weak_ptr<Container> deliveredByWalk;
};
inline std::unordered_map<uint32_t, LootRun> s_lootRun;

struct CorpseLootStats {
	uint64_t censusPasses = 0, claimed = 0, openedAdj = 0, openedWalk = 0;
	uint64_t openedPublic = 0, walkFail = 0, blacklisted = 0, guardSuppressed = 0;
	uint64_t walkArrived = 0, threatBlocked = 0;
	// Reason counters. Their absence is what hid the oscillation for three rounds:
	// "interruption drops must not blacklist" was right, but it quietly became
	// "interruption drops are not counted either", so thousands of runs ended down a
	// path no counter could see while walkFail=40 suggested the pass was barely used.
	// Rule going forward: every endLootRun exit needs a reason.
	uint64_t runsStarted = 0, walkDropped = 0, adjArmed = 0, adjCancelled = 0;
	uint64_t adjSweeps = 0, adjSweepMax = 0; // Corpses opened together, and the most in one go
};
inline CorpseLootStats s_lootStats;
// "Loot nearby corpses" of the official quick loot opens at most this many at once.
inline constexpr size_t LOOT_NEARBY_MAX = 30;

// Calls fn(corpse, pos) for every body that lies within `radius` tiles of `center`, on its floor.
template <typename Fn>
void eachCorpseNear(const Position& center, int32_t radius, Fn&& fn) {
	for (int32_t ox = -radius; ox <= radius; ox++) {
		const int32_t px = static_cast<int32_t>(center.x) + ox;
		if (px < 0 || px > 65535) continue;
		for (int32_t oy = -radius; oy <= radius; oy++) {
			const int32_t py = static_cast<int32_t>(center.y) + oy;
			if (py < 0 || py > 65535) continue;
			const Position pos(static_cast<uint16_t>(px), static_cast<uint16_t>(py), center.z);
			const auto& tile = g_game().map.getTile(pos);
			const auto* items = tile ? tile->getItemList() : nullptr;
			if (!items) continue;
			for (const auto& item : *items) {
				const auto& corpse = item ? item->getContainer() : nullptr;
				if (corpse && corpse->isCorpse()) fn(corpse, pos);
			}
		}
	}
}

// ============================================================================
// BOT_LURE_KITE — two hunt-combat behaviours, one config table, one state block.
//
// LURE. A hunting bot walks its patrol HOLDING FIRE while monsters aggro and trail
// it, engages the whole pack once enough have gathered, then goes back to luring.
// Armed by hunt_scripts.csv `min_monsters` + a level gate, or unconditionally for a
// party hunt (where the leader's silence is what keeps the supports silent — they
// mirror leaderPlayer->getAttackedCreature(), which is null while it lures).
//
// THE THING THAT MAKES LURE DANGEROUS: keep-distance retreat lives inside
// chaseTarget, which is only reachable from scanAndAttackMonster's ACTIVE-TARGET
// branch. Holding fire means no target, which means no retreat — a luring mage does
// not kite, it walks. That is why the engage trigger list is nine entries long and
// why botLureHpFloorPct exists; do not treat any of them as belt-and-braces.
//
// KITE. A keep-distance bot that has backed as far as it can (cornered, or stopped
// by the 15-tile waypoint drift cap) used to stand still and tank. It now retraces
// the patrol waypoints it ALREADY WALKED — known-walkable ground, by construction —
// ping-ponging over that stretch until the pack dies, then resumes the patrol at the
// waypoint it is physically standing on.
//
// Both states live HERE, not in BotState, for the reason LootRun documents above:
// BotState is the ABI boundary, so every future tweak would force a full rebuild
// instead of a ~21s .so build. `inline`, never `static` — a file-scope static would
// give each of the 17 engine TUs its own copy and silently fork these timers.
// ============================================================================
struct LureKiteCfg {
	// lure
	bool enable = false;
	int32_t levelFactorPct = 130;
	bool partyAlways = true;
	int32_t partyDefaultMin = 3;
	int32_t defaultMin = 2;     // solo hunts whose script names no pack size; 0 or 1 = off
	int32_t pairMaxMs = 20000;  // maxMs for a pack of two
	int32_t radius = 7;         // clamped to MONSTER_SCAN_RADIUS at load
	int32_t maxPack = 12;
	int32_t paceDist = 6;
	int32_t paceMaxMs = 4000;
	int32_t maxMs = 60000;
	int32_t hpFloorPct = 70;
	int32_t blockedMs = 3000;
	int32_t contactMs = 1500;
	int32_t decayMs = 6000;
	// kite
	bool kiteEnable = false;
	int32_t kiteDepthWps = 6;
	int32_t kiteMaxSpanTiles = 30;
	int32_t kiteMaxLegs = 6;
	int32_t kiteMaxMs = 45000;
	int32_t kiteCooldownMs = 12000;
};
inline LureKiteCfg lureCfg_;
constexpr int64_t LURE_EMPTY_RESET_MS = 5000; // nothing in tow this long = the lure clock starts over

enum class LurePhase : uint8_t { Off = 0, Luring = 1, Engaging = 2 };

// What tickLure tells doHuntPatrol to do with the rest of its tick.
enum class LureVerdict : uint8_t {
	Inactive,  // not armed — run the pre-feature path verbatim
	Luring,    // hold fire, keep walking waypoints
	Pace,      // hold fire, stand still (tail of the pack is drifting)
	Engage,    // fight: the pre-feature path, minus waypoint advancement
};

struct LureRun {
	LurePhase phase = LurePhase::Off;
	// Staleness stamp. The per-tick gate compares this to bot.huntScriptId: every other
	// gate condition (HUNTING + PATROLLING + script + armed) is equally TRUE for a NEW
	// hunt on a DIFFERENT script, which a virtual reroll during hibernation can produce.
	uint32_t scriptId = 0;
	int64_t startMs = 0;        // re-armed while the pack stays empty (LURE_EMPTY_RESET_MS)
	int64_t emptySinceMs = 0;   // nothing follows since then
	int64_t paceUntilMs = 0;
	int64_t contactSinceMs = 0; // sustained melee contact (self)
	int64_t supportSinceMs = 0; // sustained contact on a party support
	int64_t decaySinceMs = 0;   // pack below its peak
	int64_t holdUntilMs = 0;    // hunt-end lure hold (0 = not holding)
	int64_t lastMoveMs = 0;     // for the body-blocked trigger
	Position lastMovePos;
	size_t startWpIdx = 0;
	uint8_t peak = 0;
	uint8_t count = 0;          // last census, for the heartbeat line
	uint8_t supportAggro = 0;
	uint8_t lastTrigger = 0;    // which engage trigger fired (telemetry)
	uint32_t engagements = 0;
};
inline std::unordered_map<uint32_t, LureRun> s_lure;

// `/cavebot <bot> lure <n>` — session-only per-bot min_monsters override, so a spawn can
// be tested without editing authored data. Side map so /cavebot reload clears it for free.
inline std::unordered_map<uint32_t, uint8_t> s_lureOverride;

struct KiteRun {
	bool active = false;
	uint32_t scriptId = 0;      // same staleness stamp as LureRun
	size_t cursor = 0;          // patrol waypoint currently being walked to
	size_t minIdx = 0;          // back edge of the ping-pong window
	size_t anchorIdx = 0;       // forward edge = huntWaypointIdx at entry
	int8_t dir = -1;            // -1 = walking back, +1 = walking forward
	uint8_t legs = 0;           // direction reversals used
	uint8_t pathFails = 0;      // consecutive A* failures toward the cursor
	uint8_t clearTicks = 0;     // consecutive threat-free ticks
	int64_t startMs = 0;
	int64_t cooldownUntilMs = 0; // set ONLY on a give-up exit (see botKiteCooldownMs)
	// Closest this run has ever been to its current cursor, and when. Drives the
	// no-progress watchdog: a kite that is not closing on its cursor is not kiting.
	int32_t bestDist = 0;
	int64_t bestDistMs = 0; // 0 = baseline unset (fresh run, or the cursor just advanced)
};
inline std::unordered_map<uint32_t, KiteRun> s_kite;

// How long a kite may fail to close on its cursor before it gives up. Deliberately far
// below botKiteMaxMs: the timeout is the outer bound for a kite that IS working, this is
// the inner bound for one that is not, and every tick between the two is a tick with both
// target-abandonment checks suppressed for nothing.
inline constexpr int64_t KITE_NO_PROGRESS_MS = 8000;

// True while this bot is mid-kite. Read by scanAndAttackMonster to suppress BOTH
// target-abandonment checks: damage is legitimately slow while repositioning, and
// Check 1's reachability probe runs from the FLEEING position, so a target around a
// corner reads as unreachable and gets blacklisted for the rest of the lap. The kite's
// own maxLegs/maxMs plus the give-up cooldown are what bound this.
inline bool botIsKiting(uint32_t guid) {
	const auto it = s_kite.find(guid);
	return it != s_kite.end() && it->second.active;
}

inline void clearLureRun(uint32_t guid) { s_lure.erase(guid); }

// Kite state is erased EXCEPT the give-up cooldown, which must outlive the run it
// ended — that is the entire point of it.
inline void clearKiteRun(uint32_t guid, bool keepCooldown = true) {
	const auto it = s_kite.find(guid);
	if (it == s_kite.end()) return;
	const int64_t cd = it->second.cooldownUntilMs;
	if (!keepCooldown || cd == 0) {
		s_kite.erase(it);
		return;
	}
	KiteRun fresh;
	fresh.cooldownUntilMs = cd;
	it->second = fresh;
}

// ============================================================================
// RUNAWAY -- a target the bot cannot hit, most often one that runs away at low health (rules in
// bot_runawaycore.hpp, engine side in bot_runaway.cpp). `/cavebot runaway on|off|status|reset`: off = the
// behaviour before it. The meter runs in both arms, for keep-distance hunters only.
// ============================================================================
inline bool s_runawayEnabled = true;
inline std::unordered_map<uint32_t, botrunaway::Run> s_runaway;

enum class ChaseBranch : uint8_t { Walking, Pause, Kite, Drift, Retreat, Corner, Clear, Hold, Approach, NoPath, Finish, Count };

struct RunawayStats {
	int64_t fightMs = 0;
	// Pauses of 4 s and more without an attack spell: all, and those with a monster in reach meanwhile.
	uint32_t pauses = 0, idle = 0, idle6 = 0;
	int64_t pauseMs = 0, idleMs = 0, idleMaxMs = 0;
	uint32_t runners = 0, runnersFast = 0, runnersLate = 0; // targets that began to flee; dead within 8 s or not
	uint32_t stuck = 0, stuckFlee = 0;                      // dropped by the 10 s health rule
	uint32_t finishes = 0, finishKills = 0, switches = 0, pingpong = 0, kills = 0;
	uint32_t noSight = 0, noOption = 0, areaNoSight = 0, kites = 0;
	int64_t hurt = 0, xp = 0;
	std::array<uint32_t, static_cast<size_t>(botrunaway::Finish::Count)> finish {};
	std::array<uint32_t, static_cast<size_t>(ChaseBranch::Count)> chase {};
};
inline std::array<RunawayStats, 2> s_runawayStats; // [off, on] since the engine start or `runaway reset`
inline RunawayStats& runawayStats() { return s_runawayStats[s_runawayEnabled ? 1 : 0]; }

struct FightMeter {
	int64_t tickMs = 0;
	int64_t targetMs = 0;  // last tick with a target
	int64_t sinceMs = 0;   // last attack spell, or the start of the fight
	int64_t reachMs = 0;   // of that, with a monster in reach (counted after the first second)
	int64_t scanMs = 0;
	bool reach = false;
	bool noted = false;    // this pause is in the log
	int32_t hp = 0;
	uint64_t xp = 0;
	uint32_t runner = 0;
	std::vector<std::pair<uint32_t, int64_t>> runners; // still alive: id, since when it flees
};
inline std::unordered_map<uint32_t, FightMeter> s_fightMeter;
inline std::unordered_map<uint32_t, int64_t> s_lastAttackCast; // guid -> last attack spell or rune that went out

// Per-HUNT hygiene: run state only. The `/cavebot <bot> lure <n>` override deliberately
// SURVIVES — it is a "make this bot lure so I can watch it" switch, and a bot rerolls
// hunts every 20-40 minutes, so clearing it here silently disarmed the test bot on its
// next reroll (observed live 2026-08-20). Only `lure off` and unregisterBot drop it.
inline void clearLureKiteState(uint32_t guid) {
	clearLureRun(guid);
	clearKiteRun(guid, /*keepCooldown=*/false);
	s_runaway.erase(guid);
	s_fightMeter.erase(guid);
}

// Full teardown, including the debug override. Bot is leaving the engine entirely.
inline void clearLureKiteStateFull(uint32_t guid) {
	clearLureKiteState(guid);
	s_lureOverride.erase(guid);
	s_lastAttackCast.erase(guid);
}

struct PartyAssemblyCfg {
	bool enable = false;
	int32_t maxMs = 300000;       // TRAVEL+WALK budget from TRAVELLING entry
	int32_t finishMaxMs = 300000; // graceful wind-down cap; must stay >= LEAVING_PHASE_MAX_MS
};
inline PartyAssemblyCfg asmCfg_;

// [PTRAIL] 60s summary counters. Unconditional g_logger line — castLog is verboseLog-gated
// (bot_debug.cpp), so cast-only logging is NOT a usable acceptance baseline. partyTele counts
// every firing of the four existing party teleport branches (the apples-to-apples baseline,
// shipped BEFORE the feature is enabled); watchdogTele counts only teleports that fired after
// a trail cursor gave up. formationTele and respawnTele are the two ACCEPTED teleports
// (formation assembly, death-respawn rejoin), counted separately so the acceptance metric
// cannot flatter itself by hiding them.
struct PtrailCounters {
	uint32_t legs = 0, zhopOk = 0, zhopFail = 0, jumpTele = 0;
	uint32_t watchdogTele = 0, partyTele = 0, formationTele = 0, respawnTele = 0;
	uint32_t zhopAbandoned = 0; // ROUND2 A4: session dropped on convergence without a landing-z match
	int64_t lastEmitMs = 0;
};
inline PtrailCounters s_ptrail;

// BOT_PARTY_LEAK_FIX telemetry.
struct PartyLeakCounters {
	uint32_t dematerialized = 0, reclaimed = 0, orphanCleared = 0;
	int64_t lastSweepMs = 0;
};
inline PartyLeakCounters s_partyLeak;
inline uint32_t s_partyCapRefusals = 0; // BOT_PARTY_CAP telemetry
inline constexpr int64_t PARTY_LEAK_SWEEP_MS = 60000;

// ROUND2 A4: retire a ZHOP session at a CONVERGENCE site (cursor retired, direct-path supersede,
// party exit). SUCCEEDED is only ever produced on re-entry while still separated, but a successful
// hop lands the follower NEXT to the leader -> not separated -> the session used to be erased with
// no counter at all, which is why production read zhopOk=0 while hops were visibly working.
// Counts SUCCESSES ONLY: a session can also be dropped with the hop never completed (e.g. the leader
// came back down to our floor); scoring that as a failure would fabricate failures, and every genuine
// failure is already counted at the GIVE_UP sites.
inline void trailRetireZHopSession(uint32_t guid, uint8_t curZ) {
	auto it = s_followerZHopSession.find(guid);
	if (it == s_followerZHopSession.end()) {
		return;
	}
	if (curZ == it->second.expectedLanding.z) {
		s_ptrail.zhopOk++;
	} else {
		s_ptrail.zhopAbandoned++;
	}
	s_followerZHopSession.erase(it);
}

// R7 diagnostic one-shot: party-hunt support guids already logged as standing on a
// floorchange/teleport tile (the Cormaya ladder-block symptom). Re-arms when the bot
// leaves the tile, so each stall episode logs once.
inline std::unordered_set<uint32_t> s_partyFollowOnFcLogged;

// P8 inc2: compute a support's sticky cardinal formation slot (absolute tile). Cardinal (same x OR y as
// the EK) preferred so waves/beams line up; diagonal fallback when no cardinal is walkable/in-LOS. Sticky
// for >=PARTY_FORMATION_REROLL_MS unless the slot becomes invalid → the support HOLDS position instead of
// wandering. ED & MS take distinct slots via the per-tick s_partyFormationClaims set.
inline Position desiredFormationSlot(uint32_t guid, const Position& curPos, const Position& leaderPos,
	int32_t keepDist, bool preferRing, uint32_t partyHuntId) {
	const int32_t D = std::max(2, preferRing ? keepDist + 1 : keepDist);
	const int64_t nowMs = OTSYS_TIME();
	auto claimKey = [&](int32_t dx, int32_t dy) -> uint64_t {
		return (static_cast<uint64_t>(partyHuntId) << 32)
			| (static_cast<uint64_t>(static_cast<uint8_t>(dx + 100)) << 8)
			| static_cast<uint64_t>(static_cast<uint8_t>(dy + 100));
	};
	auto slotValid = [&](int32_t dx, int32_t dy, uint64_t key) -> bool {
		Position p(static_cast<uint16_t>(leaderPos.x + dx), static_cast<uint16_t>(leaderPos.y + dy), leaderPos.z);
		if (p != curPos && s_partyFormationClaims.count(key)) return false; // taken by the other support
		if (!withinLeaderShot(p, leaderPos)) return false;                  // viewport + LOS to EK
		auto tile = g_game().map.getTile(p);
		if (!tile) return false;
		if (tile->hasFlag(TILESTATE_BLOCKPATH | TILESTATE_FLOORCHANGE | TILESTATE_TELEPORT)) return false;
		if (auto cs = tile->getCreatures(); cs && !cs->empty() && p != curPos) return false;
		return true;
	};
	// Keep the current sticky offset if still valid (or not yet due for a re-roll).
	auto offIt = s_partyFormationOffset.find(guid);
	auto rollIt = s_lastSlotRollMs.find(guid);
	bool canReroll = (rollIt == s_lastSlotRollMs.end()) || (nowMs - rollIt->second >= PARTY_FORMATION_REROLL_MS);
	if (offIt != s_partyFormationOffset.end()) {
		int32_t dx = offIt->second.first, dy = offIt->second.second;
		if (slotValid(dx, dy, claimKey(dx, dy)) || !canReroll) {
			s_partyFormationClaims.insert(claimKey(dx, dy));
			return Position(static_cast<uint16_t>(leaderPos.x + dx), static_cast<uint16_t>(leaderPos.y + dy), leaderPos.z);
		}
	}
	// Monster cluster centroid (prefer the slot facing the monsters). Distance-independent.
	int64_t sumX = 0, sumY = 0; int32_t mc = 0;
	{
		auto specs = Spectators().find<Monster>(leaderPos, false, 6, 6, 6, 6);
		for (const auto& s : specs) {
			if (s->isRemoved() || s->getHealth() <= 0 || s->getPosition().z != leaderPos.z) continue;
			sumX += s->getPosition().x; sumY += s->getPosition().y; mc++;
		}
	}
	const bool haveCluster = mc > 0;
	const Position cluster(haveCluster ? static_cast<uint16_t>(sumX / mc) : leaderPos.x,
		haveCluster ? static_cast<uint16_t>(sumY / mc) : leaderPos.y, leaderPos.z);
	// (Re)roll: rank cardinals (preferred) then diagonals. Try the desired distance D first, then
	// progressively closer (D-1, D-2, >=2) so narrow/walled spawns still yield a valid slot instead of
	// clumping on the EK (P8 inc2-fix). Tie-break toward the monster cluster (face the monsters).
	struct Cand { int32_t dx, dy; bool cardinal; };
	int32_t bestDx = 0, bestDy = -D; double bestScore = -1e9; bool found = false;
	for (int32_t dd = D; dd >= 2 && !found; --dd) {
		const Cand cands[] = {
			{ 0, -dd, true }, { 0, dd, true }, { -dd, 0, true }, { dd, 0, true },
			{ -dd, -dd, false }, { dd, -dd, false }, { -dd, dd, false }, { dd, dd, false },
		};
		for (const auto& c : cands) {
			if (!slotValid(c.dx, c.dy, claimKey(c.dx, c.dy))) continue;
			double score = c.cardinal ? 100.0 : 0.0;
			if (haveCluster) {
				Position p(static_cast<uint16_t>(leaderPos.x + c.dx), static_cast<uint16_t>(leaderPos.y + c.dy), leaderPos.z);
				score -= std::max(std::abs(static_cast<int32_t>(p.x) - static_cast<int32_t>(cluster.x)),
					std::abs(static_cast<int32_t>(p.y) - static_cast<int32_t>(cluster.y)));
			}
			if (score > bestScore) { bestScore = score; bestDx = c.dx; bestDy = c.dy; found = true; }
		}
	}
	if (found) {
		s_partyFormationOffset[guid] = { static_cast<int8_t>(bestDx), static_cast<int8_t>(bestDy) };
		s_lastSlotRollMs[guid] = nowMs;
		s_partyFormationClaims.insert(claimKey(bestDx, bestDy));
		return Position(static_cast<uint16_t>(leaderPos.x + bestDx), static_cast<uint16_t>(leaderPos.y + bestDy), leaderPos.z);
	}
	return leaderPos; // no valid slot — caller's normal follow handles it
}

inline std::unordered_map<uint32_t, int64_t> s_spreadCooldown;  // guid → earliest time to try spread again

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// Fix B: Stale-range detection (bot "in range" but can't attack through walls/windows)
inline std::unordered_map<uint32_t, int64_t> s_inRangeSince;

inline std::unordered_map<uint32_t, int64_t> s_inRangeAttackSnapshot;

// Fix C: Post-combat PK immunity (prevent re-entry against same target)
inline std::unordered_map<uint32_t, uint32_t> s_lastFoughtCreature;

inline std::unordered_map<uint32_t, int64_t> s_lastCombatExitTime;

// Fix D: Return walk after combat
inline std::unordered_map<uint32_t, Position> s_returnPos;

inline std::unordered_map<uint32_t, int64_t> s_returnStartTime;

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
inline std::unordered_map<uint32_t, int64_t> s_pzRoamNextTime; // guid -> next mill-around action

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// Per-bot last position of target when on same z-level (for transition selection)
inline std::unordered_map<uint32_t, Position> s_targetLastSameZPos;

// Per-bot last time attacker was seen in spectator range (60s memory window, matches Lua)
inline std::unordered_map<uint32_t, int64_t> s_lastAttackerSeenTime;

// Per-bot timestamp when attacker stopped targeting (grace period before combat exit)
inline std::unordered_map<uint32_t, int64_t> s_combatNoTargetSince;

// BOT_PVP_REALISM per-bot transient cooldowns (cleared on death/exit, wiped on reload).
inline std::unordered_map<uint32_t, int64_t> s_pvpDanceCd;   // next allowed dance/strafe step

inline std::unordered_map<uint32_t, int64_t> s_pvpHasteCd;   // next allowed haste attempt

inline std::unordered_map<uint32_t, int64_t> s_pvpWallCd;    // next allowed wall placement

// Two-tick fleeing wall: {wallTile, deadlineMs}. Set on the step tick, executed once
// the bot has physically vacated the tile (so the wall never lands under the bot).
inline std::unordered_map<uint32_t, std::pair<Position, int64_t>> s_pvpPendingWall;

struct GangTileClaim { uint32_t guid = 0; int64_t expiry = 0; };

struct GangMember {
	uint32_t guid = 0;
	Position stagePos;     // PZ-edge tile the member waits on before the burst
	Position attackPos;    // non-PZ tile it steps out to (adjacent for surrounders, ranged otherwise)
	bool ready = false;    // arrived at stagePos
	bool unjustified = false; // owns a skull-reservation slot (victim was unskulled)
	bool surrounder = false;  // level > victim.level/2 -> takes an adjacent tile and boxes
	Position heldTile;     // sticky surround tile (anti-thrash)
	int8_t heldTicks = 0;
	bool teleportFailed = false; // summon teleport skipped (stage tile occupied) -> abort this member
};

struct GangSession {
	uint32_t id = 0;
	uint32_t targetId = 0;
	std::vector<GangMember> members;
	int64_t burstDeadline = 0;
	bool engaged = false;       // barrier released -> all members burst
	bool noAoe = true;          // members are forced single-target (only ever hit the victim)
	uint8_t openMode = 0;       // 0 = nuke-first, 1 = engage-then-trap (50/50, per session)
	int64_t nukeHoldUntil = 0;  // mode 1: suppress nukes until this time (trap first)
	std::unordered_map<uint64_t, GangTileClaim> wallClaims; // packedPos -> who walls it
	// #28 squad tactics. focusId = the ONE creature every member hits (starts as targetId, the
	// raid victim); held until focusLockUntil so the squad commits instead of oscillating.
	uint32_t focusId = 0;
	int64_t focusLockUntil = 0;
	int64_t focusLastHpDropMs = 0; // last time the focus reached a new HP low (stall detect)
	int32_t focusLowHp = 0;
	int64_t startedMs = 0;   // first member tick after the burst (DISENGAGE session clock)
	int64_t lastSeenMs = 0;  // last time ANY member had the focus on screen
	bool trapLogged = false; // TRAP_TARGET entered (logged once per session)
};

inline std::unordered_map<uint32_t, GangSession> s_gangSessions; // sessionId -> session

inline std::unordered_map<uint32_t, uint32_t>    s_gangByGuid;   // member guid -> sessionId

inline std::unordered_set<uint32_t>              s_gangNoAoe;    // guids forced single-target in castSpell
inline std::unordered_set<uint32_t>              s_noSplash;     // guids that may hurt nothing but their target: no chain spells and no exploding arrows either

inline std::unordered_map<uint32_t, int64_t>     s_gangNextScan; // guid -> next initiation scan time

inline std::unordered_map<uint32_t, int32_t>     s_gangVictimLastDist; // guid -> last-tick dist (flee detect)

inline std::unordered_map<uint32_t, int32_t>     s_gangFleeStreak;     // guid -> consecutive dist-increase ticks

inline std::unordered_map<uint32_t, Position>    s_gangVictimLastPos;  // guid -> last-seen victim pos (moving detect)

inline std::unordered_map<uint32_t, int64_t>     s_gangBoxRollNext;    // guid -> next box wall-roll time

inline uint32_t s_gangSessionSeq = 1;

inline int32_t  s_gangPlannedUnjustified = 0; // reserved skull budget across all live gangs

inline int64_t  s_gangLastInitTickMs = 0;     // soft guard: at most ~one new gang formed per tick

// GLOBAL (cross-session) reservation of every live raid's stage + attack tiles -> owner guid.
// Prevents two concurrent raids from seating bots on the same sqm (which the FLAG_NOLIMIT summon
// teleport would happily STACK, leaving an invisible bot still attacking when the top one dies).
inline std::unordered_map<uint64_t, uint32_t> s_gangClaimedTiles; // packedPos -> owner guid

inline uint64_t gangPackPos(const Position& p) {
	return (static_cast<uint64_t>(p.x) << 32) | (static_cast<uint64_t>(p.y) << 16) | p.z;
}

// True if `cid` is already the victim of a live raid (one-raid-per-victim guard).
inline bool gangVictimAlreadyTargeted(uint32_t cid) {
	for (const auto& [id, s] : s_gangSessions) {
		if (s.targetId == cid) return true;
	}
	return false;
}

// Recent gang-mates: after a raid, members stay white-skulled for a while. This remembers who
// raided together (botGuid -> {allyGuid -> expiryMs}) so they never vigilante / random-PK each
// other, WITHOUT disabling bot-on-bot vigilante against non-allies. Outlives the gang session
// (the brawl risk is AFTER exitPK). Lazily pruned; wiped on reload (statics reset).
inline std::unordered_map<uint32_t, std::unordered_map<uint32_t, int64_t>> s_gangRecentAllies;

inline constexpr int64_t GANG_ALLY_TTL_MS = 20 * 60 * 1000; // ~white-skull lifetime + buffer

inline bool gangIsRecentAlly(uint32_t botGuid, uint32_t otherGuid) {
	auto it = s_gangRecentAllies.find(botGuid);
	if (it == s_gangRecentAllies.end()) return false;
	auto jt = it->second.find(otherGuid);
	if (jt == it->second.end()) return false;
	if (OTSYS_TIME() > jt->second) { it->second.erase(jt); return false; } // expired -> prune
	return true;
}

// Per-victim raid cooldown (victim player GUID -> expiryMs): once a victim is jumped it can't be
// jumped again until this expires (config botGangVictimCooldownSec, default 1 day). Lazily pruned;
// wiped on reload. GUIDs are stable + never reused, so this safely survives the victim's death.
inline std::unordered_map<uint32_t, int64_t> s_gangVictimCooldown;

inline bool gangVictimOnCooldown(uint32_t victimGuid) {
	auto it = s_gangVictimCooldown.find(victimGuid);
	if (it == s_gangVictimCooldown.end()) return false;
	if (OTSYS_TIME() >= it->second) { s_gangVictimCooldown.erase(it); return false; } // expired -> prune
	return true;
}

// PK re-engage: track target after give-up for potential re-engagement (declared here so leaveGang
// can clear it). guid -> target creature ID / expiry timestamp.
inline std::unordered_map<uint32_t, uint32_t> s_reengageTarget;

inline std::unordered_map<uint32_t, int64_t> s_reengageUntil;

// The ONLY teardown path for a gang member. Releases its skull reservation + wall claims and
// GCs the session when empty. Called from burst hand-off, staging abort, exitPK, and every
// deactivate/death path (mirrors the s_pvp* static cleanup).
// #256: every end of a membership is one [GANG] member-exit line with a reason. `why` nullptr = the
// caller has already logged it (exitPK).
inline void leaveGang(uint32_t guid, const char* why = "teardown") {
	s_gangPzSince.erase(guid);
	s_gangApproachNext.erase(guid);
	s_gangPzLogNext.erase(guid);
	if (why && s_gangByGuid.count(guid) > 0) {
		botlog::debug("[GANG] member-exit guid={} reason={} stage=off-pk", guid, why);
	}
	s_gangNoAoe.erase(guid);
	// A gang member must never carry a solo re-engage onto its (now-finished) raid victim.
	s_reengageTarget.erase(guid);
	s_reengageUntil.erase(guid);
	auto si = s_gangByGuid.find(guid);
	if (si == s_gangByGuid.end()) return;
	auto se = s_gangSessions.find(si->second);
	if (se != s_gangSessions.end()) {
		auto& s = se->second;
		for (auto it = s.members.begin(); it != s.members.end(); ++it) {
			if (it->guid == guid) {
				if (it->unjustified && s_gangPlannedUnjustified > 0) s_gangPlannedUnjustified--;
				// Release this member's global stage + attack tile reservations (owner-guarded).
				auto rel = [&](const Position& p) {
					auto ct = s_gangClaimedTiles.find(gangPackPos(p));
					if (ct != s_gangClaimedTiles.end() && ct->second == guid) s_gangClaimedTiles.erase(ct);
				};
				rel(it->stagePos);
				rel(it->attackPos);
				s.members.erase(it);
				break;
			}
		}
		for (auto it = s.wallClaims.begin(); it != s.wallClaims.end();) {
			it = (it->second.guid == guid) ? s.wallClaims.erase(it) : std::next(it);
		}
		if (s.members.empty()) s_gangSessions.erase(se);
	}
	s_gangByGuid.erase(si);
}

// ============================================================================
// #28 / #103 exiva probe chase of a lost PvP target (bot_combat.cpp pvpHandleLostTarget).
// Off screen the bot no longer reads the target's exact position: it casts the real exiva, turns
// the bearing into a direction, and walks 4-10 steps that way.
// ============================================================================
struct ExivaChase {
	int64_t lostSinceMs = 0;    // 0 = target on screen
	int64_t lastProgressMs = 0; // window anchor: lost time, then every exiva that did not lose ground
	int64_t nextCastMs = 0;     // per-bot cooldown
	int32_t lastDist = -1;      // distance at the previous exiva
	int32_t strikes = 0;        // exivas that lost ground / could not walk
	int32_t legs = 0;           // extra legs walked on the last bearing while the cooldown runs
	int8_t bearingDx = 0, bearingDy = 0;
};
inline std::unordered_map<uint32_t, ExivaChase> s_exivaChase; // guid -> chase state
inline int64_t s_exivaLastGlobalMs = 0;                       // 250 ms population-wide gap
inline constexpr int64_t EXIVA_BOT_COOLDOWN_MS = 12000;
inline constexpr int64_t EXIVA_GLOBAL_GAP_MS = 250;
inline constexpr int64_t EXIVA_WINDOW_MS = 18000;
inline constexpr int32_t EXIVA_MAX_STRIKES = 3;
inline constexpr int32_t EXIVA_FLOOR_RANGE = 100; // exiva "close" band: cross-floor chase allowed
inline constexpr int32_t EXIVA_MAX_LEGS = 2;      // bearing legs walked between two exivas
inline constexpr int64_t GANG_UNSEEN_DISENGAGE_MS = 20000;
inline constexpr int64_t GANG_SESSION_MAX_MS = 5 * 60 * 1000;
inline constexpr int64_t GANG_TRAP_WALL_CD_MS = 1500;

// ============================================================================
// #87 sparring (bot_spar.cpp). Two awake bots of a similar level outside a depot form a REAL
// party (partners never skull each other on this server: Player::onAttackedCreature skips the
// skull/pz block for isPartner), trade capped hits until one is below 30 %, heal each other back,
// then disband. Never a real player, never lethal.
// ============================================================================
enum class SparPhase : uint8_t { APPROACH, FIGHT, HEAL };
struct SparPair {
	uint32_t id = 0;
	uint32_t a = 0, b = 0;      // guids; a = party leader (created the party)
	SparPhase phase = SparPhase::APPROACH;
	int64_t startMs = 0;
	int64_t phaseMs = 0;
	bool partyOurs = false;     // we created the Canary party -> we disband it
	bool forced = false;        // /cavebot spar
	int32_t hits = 0, heals = 0;
	int32_t minHpPctA = 100, minHpPctB = 100;
};
inline std::unordered_map<uint32_t, SparPair> s_sparPairs;   // pairId -> pair
inline std::unordered_map<uint32_t, uint32_t> s_sparByGuid;  // guid -> pairId
inline std::unordered_map<uint32_t, int64_t> s_sparNextHit;  // guid -> next hit / heal time
inline std::unordered_map<uint32_t, int64_t> s_sparCooldown; // guid -> no new spar before
inline std::unordered_map<uint64_t, int64_t> s_sparRematch;  // packed pair -> no rematch before
inline std::unordered_map<uint32_t, int64_t> s_sparNextScan; // guid -> next pairing scan
inline uint32_t s_sparSeq = 1;
inline uint64_t sparPairKey(uint32_t x, uint32_t y) {
	return x < y ? (static_cast<uint64_t>(x) << 32) | y : (static_cast<uint64_t>(y) << 32) | x;
}
inline bool isSparring(uint32_t guid) { return s_sparByGuid.count(guid) > 0; }
inline constexpr int32_t SPAR_STOP_HP_PCT = 30;    // fight until one is below this
inline constexpr int32_t SPAR_FLOOR_HP_PCT = 26;   // a hit never takes anyone below this
inline constexpr int32_t SPAR_HEALED_HP_PCT = 90;  // heal phase ends when both are back here
inline constexpr int64_t SPAR_FIGHT_MAX_MS = 180000;
inline constexpr int64_t SPAR_HEAL_MAX_MS = 60000;
inline constexpr int64_t SPAR_APPROACH_MAX_MS = 20000;
inline constexpr int32_t SPAR_DEPOT_RADIUS = 12;   // "outside the depot": within this of a depot POI
inline constexpr int32_t SPAR_PARTNER_RADIUS = 7;
inline constexpr int64_t SPAR_SCAN_MS = 60000; // one pairing roll per bot per minute

// ============================================================================
// #99 recovery: fruitless fights + death loops (bot_recovery.cpp). Bot-local, engine-lifetime.
// ============================================================================
struct FightProgress {
	int64_t engagedSinceMs = 0;
	int64_t lastProgressMs = 0;  // last new HP low on any target, or a kill
	int64_t lastEngagedMs = 0;   // last tick the bot had a target (fight-over detect)
	std::unordered_map<uint32_t, int32_t> lowHp; // creature id -> lowest HP seen
};
inline std::unordered_map<uint32_t, FightProgress> s_fightProgress; // guid -> current fight
struct BotDeathRecord { std::string type; Position pos; int64_t ms = 0; };
inline std::unordered_map<uint32_t, std::vector<BotDeathRecord>> s_botDeaths; // guid -> recent deaths
// guid -> lowercase creature type -> avoid until (death loop / fruitless fight, 30 min each)
inline std::unordered_map<uint32_t, std::unordered_map<std::string, int64_t>> s_avoidType;
struct AvoidSpot { Position pos; int64_t untilMs = 0; };
inline std::unordered_map<uint32_t, std::vector<AvoidSpot>> s_avoidSpots; // guid -> death spots
inline std::unordered_set<uint32_t> s_deathLoopAbortPending; // abort the resumed hunt after respawn
inline constexpr int64_t FRUITLESS_MS = 60000;
inline constexpr int64_t FIGHT_OVER_GAP_MS = 8000;
inline constexpr int64_t DEATH_LOOP_WINDOW_MS = 30 * 60 * 1000;
inline constexpr int64_t DEATH_AVOID_MS = 30 * 60 * 1000;
inline constexpr int32_t DEATH_SPOT_RADIUS = 10;

// #98 RESUPPLYING stall detector (bot_recovery.cpp). One record per bot, live and virtual twin.
// "Progress" = the bot moved a tile, or prepareStep / cityRouteIdx changed. "In flight" = anything
// the resupply is DESIGNED to wait on (walk queue, walk pause, floor change, depot/shop dwell,
// action-waypoint hold, bot-yield hold, team-return hold); each re-arms the clock. A gap of
// RESUP_GAP_MS between two checks (combat, PZ lock, in-view walk-in, hibernation) restarts it.
struct ResupplyStall {
	Position pos;
	int64_t lastSeenMs = 0;
	int64_t lastProgressMs = 0;
	int64_t stallSinceMs = 0;   // first detection of the current stall (resolve latency)
	size_t routeIdx = 0;
	uint8_t step = 0xFF;
	uint8_t level = 0;          // 0 none, 1 re-issued, 2 next stop, 3 fallback
	bool virt = false;
};
inline std::unordered_map<uint32_t, ResupplyStall> s_resupStall;
inline constexpr int64_t RESUP_STALL_MS = 60000;     // no progress and nothing in flight
inline constexpr int64_t RESUP_ESCALATE_MS = 5000;   // a step that did not help -> the next one
inline constexpr int64_t RESUP_GAP_MS = 5000;        // check not run for this long -> restart
struct ResupplyStallStats {
	uint32_t stalls = 0, reissue = 0, nextStop = 0, fallback = 0, resolved = 0, virt = 0;
	int64_t resolveMsMax = 0;
};
inline ResupplyStallStats s_resupStall60s;

// #100 period-2/3 oscillation detector (bot_recovery.cpp). Runs only when an awake bot's tile
// changed (processBot's move branch), only for goal-directed walking (HUNTING without a target,
// TRAVELING). ring[0] = newest distinct tile, packed. Same counting as the audit's pathout osc.
struct OscTrack {
	uint64_t ring[3] {};
	uint64_t ctx = 0;           // state/phase/prepareStep/route flag/patrol cycle: change = new episode
	int64_t lastMs = 0;
	size_t bestIdx = 0;         // furthest waypoint / route index of the episode: beyond = progress
	uint8_t n = 0;
	uint8_t osc2 = 0, osc3 = 0;
	bool fired = false;         // logged once per episode
	uint64_t pairA = 0, pairB = 0; // The two tiles of the last period-2 detection ...
	size_t pairIdx = SIZE_MAX;     // ... its waypoint / route index ...
	uint32_t pairCtx = 0;          // ... and script + phase: how often in a row, since when
	uint8_t pairRepeats = 0;
	int64_t pairSinceMs = 0;
};
inline std::unordered_map<uint32_t, OscTrack> s_osc;
inline constexpr uint8_t OSC_P2_RETURNS = 4;  // A B A B A B   = 3 periods
inline constexpr uint8_t OSC_P3_RETURNS = 6;  // A B C A B C A B C = 3 periods
inline constexpr int64_t OSC_GAP_MS = 10000;  // no tile change for this long -> new episode
inline constexpr uint8_t OSC_SKIP_REPEATS = 3;         // Same two tiles, same waypoint -> skip the waypoint
inline constexpr int64_t OSC_SKIP_MIN_MS = 20000;      // but not before the re-plan had this long to work
inline constexpr int64_t OSC_SKIP_WINDOW_MS = 600000;  // all of them within this time
struct OscStats {
	uint32_t moves = 0, detect = 0, p2 = 0, p3 = 0, fc = 0, excluded = 0, skip = 0;
};
inline OscStats s_osc60s;
inline int64_t s_recovery60sLastMs = 0;

// #8 immune box + immune hunt filter (bot_recovery.cpp).
// What the bot can damage, as combat-type bits (index = CombatType_t, all < COMBAT_COUNT):
// auto100 = auto-attack types (they hurt unless the resist is 100), spell50 = castable attack-spell
// types (the spell selectors skip resist >= 50). `any` = a source of unknown type: hurts everything.
struct BotHurtProfile {
	bool any = false;
	uint16_t auto100 = 0;
	uint16_t spell50 = 0;
};
// A solo hunting bot whose route recovery keeps failing from one spot while the only monsters next
// to it are ones it cannot hurt. tries = recovery attempts (WP_RECOVER walk, wp-skip-timeout,
// wp-skip-pathfail) from within 1 sqm of `anchor`; fire = threshold reached, the hunt phase acts.
struct ImmuneBox {
	Position anchor;
	int64_t firstMs = 0;
	int64_t lastMs = 0;
	uint32_t tries = 0;
	bool fire = false;
	std::vector<std::string> types; // lowercase names of the unhurtable neighbours
};
inline std::unordered_map<uint32_t, ImmuneBox> s_immuneBox;
inline constexpr uint32_t IMMUNE_BOXED_TRIES = 8;       // live: 65 WP_RECOVER in 10 min, ~9 s apart
inline constexpr int64_t IMMUNE_BOXED_MIN_MS = 60000;   // and at least this long boxed
inline constexpr int64_t IMMUNE_BOXED_GAP_MS = 90000;   // no try for this long -> a new streak
struct ImmuneHuntStats {
	uint32_t picks = 0;     // hunt picks that ran the filter (live + virtual)
	uint32_t excluded = 0;  // scripts the filter rejected over those picks
	uint32_t virt = 0;      // ... of which in the virtual twin
	uint32_t boxed = 0;     // [IMMUNE_BOXED] exits
	uint32_t restoreDrop = 0; // #392: restored hunts dropped by the filter ([IMMUNE_HUNT] restore-drop)
	std::unordered_map<uint32_t, uint32_t> byScript; // script id -> rejections
};
inline ImmuneHuntStats s_immuneHunt60s;
inline bool s_immuneHuntScriptsLogged = false; // one [IMMUNE_HUNT] scripts line per engine load

// #406: hunt_scripts.csv `vocation_mask`, one bit per base vocation: 1 MS, 2 ED, 4 RP, 8 EK, 16 MK.
// 0 (or an empty cell) means every vocation. So does any mask holding all four classic bits (15): the
// importers wrote 15 for "all" before the monk existed, so 15 keeps admitting a monk. A restrictive
// mask (2 = druid-only spheres, 4 = an RP script) admits a monk with bit 16 OR bit 8: owner decision
// 2026-12-02, a monk is melee like the knight, so every knight-allowed hunt (8, 12, 24...) is a monk
// hunt too. Bit 32 ("strict") switches that off for a script whose entrance really checks the base
// vocation: 316 Elemental Spheres - EK enters by the knight soil forcefield (movements_soil_entrance.lua
// compares getBaseId() with KNIGHT), which bounces a monk, so 316 is 40 = EK + strict.
// huntVocMaskEffective folds the rules in; every check (solo, party, restore) goes through it.
inline constexpr uint32_t HUNT_VOC_MASK_CLASSIC_ALL = 15;
inline constexpr uint32_t HUNT_VOC_BIT_KNIGHT = 8;
inline constexpr uint32_t HUNT_VOC_BIT_MONK = 16;
inline constexpr uint32_t HUNT_VOC_MASK_ALL = 31;
inline constexpr uint32_t HUNT_VOC_BIT_STRICT = 32;
inline constexpr uint32_t HUNT_VOC_MASK_MAX = 63; // loader + validate.py range
inline constexpr uint32_t huntVocBit(uint8_t baseVoc) {
	if (baseVoc >= 1 && baseVoc <= 4) return 1u << (baseVoc - 1);
	return baseVoc == BOT_BASE_VOC_MONK ? HUNT_VOC_BIT_MONK : 0u;
}
// The vocation bits a script admits once the "all", monk-via-knight and strict rules are applied.
inline constexpr uint32_t huntVocMaskEffective(uint32_t mask) {
	const bool strict = (mask & HUNT_VOC_BIT_STRICT) != 0;
	mask &= HUNT_VOC_MASK_ALL;
	if (mask == 0 || (mask & HUNT_VOC_MASK_CLASSIC_ALL) == HUNT_VOC_MASK_CLASSIC_ALL) return HUNT_VOC_MASK_ALL;
	return (!strict && (mask & HUNT_VOC_BIT_KNIGHT)) ? (mask | HUNT_VOC_BIT_MONK) : mask;
}
inline constexpr bool huntVocMaskAllows(uint32_t mask, uint8_t baseVoc) {
	return (huntVocMaskEffective(mask) & huntVocBit(baseVoc)) != 0;
}
// True when the monk gets this script only through the knight bit (no bit 16, not an "all" mask).
inline constexpr bool huntVocMonkViaKnight(uint32_t mask) {
	return !(mask & HUNT_VOC_BIT_MONK) && (huntVocMaskEffective(mask) & HUNT_VOC_BIT_MONK)
		&& huntVocMaskEffective(mask) != HUNT_VOC_MASK_ALL;
}
static_assert(huntVocMaskAllows(8, BOT_BASE_VOC_MONK) && huntVocMaskAllows(12, BOT_BASE_VOC_MONK));
static_assert(!huntVocMaskAllows(40, BOT_BASE_VOC_MONK) && huntVocMaskAllows(40, 4) && !huntVocMaskAllows(40, 2));
static_assert(huntVocMaskAllows(56, BOT_BASE_VOC_MONK) && huntVocMonkViaKnight(8) && !huntVocMonkViaKnight(40));
static_assert(!huntVocMaskAllows(2, BOT_BASE_VOC_MONK) && !huntVocMaskAllows(4, BOT_BASE_VOC_MONK));
static_assert(huntVocMaskAllows(15, BOT_BASE_VOC_MONK) && huntVocMaskAllows(0, BOT_BASE_VOC_MONK));
static_assert(huntVocMaskAllows(16, BOT_BASE_VOC_MONK) && !huntVocMaskAllows(16, 4) && !huntVocMaskAllows(8, 1));
struct VocMaskStats {
	uint32_t picks = 0;        // solo picks that ran the filter (live + virtual)
	uint32_t excluded = 0;     // scripts it rejected over those picks
	uint32_t virt = 0;         // ... of which in the virtual twin
	uint32_t partyPicks = 0;   // party formations that ran it (live + virtual, not admin-forced)
	uint32_t partyExcluded = 0; // scripts a party member did not fit
	uint32_t restoreDrop = 0;  // restored hunts dropped because the bot does not fit the mask
	std::unordered_map<uint32_t, uint32_t> byScript; // script id -> rejections (solo + party)
};
inline VocMaskStats s_vocMask60s;

// #508 party team gate counters. 60s window (reset by the [VOC_MASK] summary) + totals since load.
struct PartyGateStats {
	uint32_t decisions = 0;   // non-forced formations that ran the script filter (live + virtual)
	uint32_t gated = 0;       // ... of which refused at least one script
	uint32_t emptied = 0;     // ... of which were left with no eligible script by the gate
	uint32_t rejects = 0;     // scripts refused
	uint32_t teamOk = 0;      // formations placed on a tolerance-only script that passed the gate
	uint32_t hardGate = 0;    // #328: rejects because a member is below the script's level door / storage gate
	std::unordered_map<uint32_t, uint32_t> byScript; // script id -> rejections
};
inline PartyGateStats s_partyGate60s;
inline uint64_t s_partyGateRejectTotal = 0;
inline uint64_t s_partyGateTeamOkTotal = 0;
inline bool s_vocMaskScriptsLogged = false; // one [VOC_MASK] scripts line per engine load

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// Find a random PZ-safe tile reachable from bot's current position without leaving PZ.
// Uses BFS constrained to PZ tiles only, guaranteeing the path stays within the depot.
inline Position findRandomReachablePZTile(const Position& startPos) {
	std::vector<Position> candidates;
	std::unordered_set<uint64_t> visited;

	auto posKey = [](const Position& p) -> uint64_t {
		return (static_cast<uint64_t>(p.x) << 32) | (static_cast<uint64_t>(p.y) << 16) | p.z;
	};

	std::queue<Position> queue;
	queue.push(startPos);
	visited.insert(posKey(startPos));

	static constexpr int32_t BFS_MAX_TILES = 200;
	static constexpr int32_t MIN_DIST = 3;
	int32_t tilesVisited = 0;

	static constexpr int32_t dx[] = { 0, 1, 0, -1, 1, 1, -1, -1 };
	static constexpr int32_t dy[] = { -1, 0, 1, 0, -1, 1, 1, -1 };

	while (!queue.empty() && tilesVisited < BFS_MAX_TILES) {
		Position cur = queue.front();
		queue.pop();
		tilesVisited++;

		int32_t dist = std::max(
			std::abs(static_cast<int32_t>(cur.x) - static_cast<int32_t>(startPos.x)),
			std::abs(static_cast<int32_t>(cur.y) - static_cast<int32_t>(startPos.y)));
		if (dist >= MIN_DIST) {
			candidates.push_back(cur);
		}

		for (int d = 0; d < 8; d++) {
			Position next;
			next.x = static_cast<uint16_t>(static_cast<int32_t>(cur.x) + dx[d]);
			next.y = static_cast<uint16_t>(static_cast<int32_t>(cur.y) + dy[d]);
			next.z = startPos.z;

			uint64_t key = posKey(next);
			if (visited.count(key)) continue;
			visited.insert(key);

			auto tile = g_game().map.getTile(next);
			if (!tile) continue;
			if (!tile->hasFlag(TILESTATE_PROTECTIONZONE)) continue;
			if (tile->hasFlag(TILESTATE_BLOCKSOLID) || tile->hasFlag(TILESTATE_BLOCKPATH)) continue;

			queue.push(next);
		}
	}

	if (candidates.empty()) return Position();
	return candidates[uniform_random(0, static_cast<int32_t>(candidates.size()) - 1)];
}

// BFS from bot position through walkable PZ tiles to find reachable non-PZ tiles at PZ boundary.
// Returns a random one from the candidates found (guarantees pathfinding reachability).
inline Position findClosestNonPZTile(const Position& startPos) {
	std::vector<Position> candidates;
	std::unordered_set<uint64_t> visited;

	auto posKey = [](const Position& p) -> uint64_t {
		return (static_cast<uint64_t>(p.x) << 32) | (static_cast<uint64_t>(p.y) << 16) | p.z;
	};

	static constexpr int32_t dx[] = { 0, 1, 0, -1, 1, 1, -1, -1 };
	static constexpr int32_t dy[] = { -1, 0, 1, 0, -1, 1, 1, -1 };

	std::queue<Position> queue;
	queue.push(startPos);
	visited.insert(posKey(startPos));

	static constexpr int32_t BFS_MAX_TILES = 300;
	int32_t tilesVisited = 0;

	while (!queue.empty() && tilesVisited < BFS_MAX_TILES) {
		Position cur = queue.front();
		queue.pop();
		tilesVisited++;

		for (int d = 0; d < 8; d++) {
			Position next;
			next.x = static_cast<uint16_t>(static_cast<int32_t>(cur.x) + dx[d]);
			next.y = static_cast<uint16_t>(static_cast<int32_t>(cur.y) + dy[d]);
			next.z = startPos.z;

			uint64_t key = posKey(next);
			if (visited.count(key)) continue;
			visited.insert(key);

			auto tile = g_game().map.getTile(next);
			if (!tile) continue;
			if (tile->hasFlag(TILESTATE_BLOCKSOLID) || tile->hasFlag(TILESTATE_BLOCKPATH)) continue;
			if (tile->hasFlag(TILESTATE_FLOORCHANGE)) continue;

			if (!tile->hasFlag(TILESTATE_PROTECTIONZONE)) {
				// Found a reachable non-PZ tile at PZ boundary
				candidates.push_back(next);
				// Don't expand further from non-PZ tiles — we want tiles right at the boundary
				continue;
			}

			// PZ tile — keep expanding
			queue.push(next);
		}
	}

	if (candidates.empty()) return Position();
	return candidates[uniform_random(0, static_cast<int32_t>(candidates.size()) - 1)];
}

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
struct BotDebugCfg {
	bool enabled = false;
	bool gridEnabled = true;
	bool eventsEnabled = true;
	int32_t snapshotMs = 2000;
	int64_t debugStartTime = 0;     // OTSYS_TIME when "debug on" was issued
	int64_t lastSnapshot = 0;       // last heartbeat emission timestamp
	int64_t lastBotTickTime = 0;    // last time THIS bot was processed (for tickGap)
	int64_t lastEventTime = 0;      // last event emission (for inter-event gap)
	int64_t lastWalkTargetSetTime = 0;  // for stuck-detector
	Position lastWalkTarget;

	// Spell-impact tracking: capture before cast, evaluate next tick
	struct PendingCast {
		bool active = false;
		int64_t emittedAt = 0;             // when pre-cast frame was logged
		std::string descriptor;             // "AOE_SPELL exori dir=N words=exori"
		std::vector<Position> areaTiles;   // post-rotation affected tiles
		std::unordered_map<uint32_t, std::tuple<std::string, int32_t, int32_t>> preTargets;
		// creatureId → {name, dx, dy} captured at cast time (dx/dy relative to bot)
		std::unordered_map<uint32_t, int32_t> preHp;     // creatureId → HP at cast time
		std::unordered_map<uint32_t, int32_t> preMaxHp;  // creatureId → MaxHP at cast time
	};
	PendingCast pending;
};

inline std::unordered_map<uint32_t, BotDebugCfg> s_debugConfigs;

inline BotDebugCfg* getDebugCfg(uint32_t guid) {
	auto it = s_debugConfigs.find(guid);
	return it != s_debugConfigs.end() && it->second.enabled ? &it->second : nullptr;
}

// ============================================================================
// BOT_TEST_HARNESS Phase 2 — audit stream, ENGINE side (implementation: bot_debug.cpp).
//
// The file writer and the settings live in the main binary (bot_audit_sink.hpp); this side
// only decides what to record. Rules (plan REVISION 1, findings R4/R5/R10):
//   * NO threads. Hooks append to s_audBuf on the dispatcher; BotEngine::auditTick() flushes
//     it once per tick (and the destructor/deactivateAll flush the tail before a reload).
//   * Off = ONE load: every hook starts with audOn()/audFor(), which test s_aud.mask. The mask
//     is rebuilt only when the sink's generation counter moves (polled once per tick).
//   * Per-bot kinds (probe/state/wake/hib/walkpause/path/pathout/decide) fire only for
//     WATCHED bots; census (all bots, hibernated included) and cmd are global.
//   * Timestamps are wall-clock epoch ms (system_clock), never OTSYS_TIME.
// Envelope (plan §3.2, append-only keys): {"v":1,"ts":<epoch ms>,"seq":n,"src":"srv",
//   "k":"<kind>","guid":..,"cid":<0x10000000+guid>,"bot":"Name","pos":[x,y,z],"st":"IDLE","hib":0|1, ...}
// ============================================================================
enum BotAuditKind : uint32_t {
	AUD_PROBE = 1u << 0,
	AUD_STATE = 1u << 1,
	AUD_WAKE = 1u << 2,
	AUD_HIB = 1u << 3,
	AUD_WALKPAUSE = 1u << 4,
	AUD_PATH = 1u << 5,
	AUD_PATHOUT = 1u << 6,
	AUD_DECIDE = 1u << 7,
	AUD_CMD = 1u << 8,   // written by the main binary (Game.botCommand); listed for status only
	AUD_CENSUS = 1u << 9,
};
// Kinds a `watch *` (every bot) may record. Only LOW-RATE events: per-tick kinds (path: one per
// goTo, probe, walkpause) need an explicitly NAMED bot, or `*` would turn into hundreds of KB/s of
// synchronous writes on the dispatcher. pathout under `*` is further limited to osc/stuck/abandoned
// (route "arrived" is per-route and named-only).
inline constexpr uint32_t AUD_WATCHALL_KINDS = AUD_WAKE | AUD_HIB | AUD_STATE | AUD_DECIDE | AUD_PATHOUT;

struct BotAuditCache {
	uint32_t mask = 0;                 // 0 = audit off. THE one load every hook pays.
	uint32_t gen = 0xFFFFFFFFu;        // sink generation this cache was built from
	bool watchAll = false;             // "*" in the watch list (event kinds only)
	std::vector<std::string> watchNamesLower;
	std::unordered_set<uint32_t> watch; // resolved guids of the NAMED watched bots
	int64_t probeMs = 500;
	int64_t censusMs = 10000;
	int64_t lastResolveMs = 0;
};
inline BotAuditCache s_aud;
inline std::string s_audBuf;          // pending NDJSON lines, flushed by auditTick
// Teardown guard (trivially destructible, constant-initialised). The guard object below is defined
// AFTER s_audBuf, so (inline-variable partial ordering) it is constructed after and destroyed BEFORE
// s_audBuf. At process exit the .so's statics can die before BotEngineLoader's own destructor runs
// ~BotEngine -> botAudFlush; that flush then sees false and leaves the dead buffer alone.
inline bool s_audAlive = false;
struct BotAudAliveGuard {
	BotAudAliveGuard() { s_audAlive = true; }
	~BotAudAliveGuard() { s_audAlive = false; }
};
inline BotAudAliveGuard s_audAliveGuard;
inline uint64_t s_audDropped = 0;     // lines dropped by the buffer cap (sink unreachable)
inline int64_t s_audLastCensusMs = 0;
inline uint8_t s_audLastActOutcome = 0xFF; // set by recordActOutcome, read by the reroll decide hook

// Per-watched-bot audit bookkeeping (lives outside BotState: BotState is ABI).
struct BotAuditBotState {
	bool init = false;
	BotAIState st = BotAIState::INACTIVE;
	HuntPhase ph = HuntPhase::PREPARING;
	int64_t lastProbeMs = 0;
	std::string lastLog;               // last castLog line (the "why" for state records)
	int64_t lastLogMs = 0;
	int64_t tickUs = 0;                // last processBot wall time
	int64_t wakeAtMs = 0;              // set by the wake hook, cleared by the first AI tick
	Position ring[4] {};               // last distinct positions (oscillation detector)
	uint8_t ringN = 0;
	uint8_t osc2 = 0, osc3 = 0;
	int64_t oscLastEmitMs = 0;
};
inline std::unordered_map<uint32_t, BotAuditBotState> s_audBot;

// #119 (review): goTo's direct-first attempt is OPT-IN per call site. Only plain walk callers --
// the waypoint follower's non-NODE branch, the idle/POI walk and the depot walks -- open a
// GoToDirectFirstScope; chase/flee/combat walks and the NODE 9-candidate probe never do, because
// their targets move or rotate every call and each would pay a failed direct search.
inline bool s_goToDirectFirstOptIn = false;
struct GoToDirectFirstScope {
	bool prev;
	GoToDirectFirstScope() : prev(s_goToDirectFirstOptIn) { s_goToDirectFirstOptIn = true; }
	~GoToDirectFirstScope() { s_goToDirectFirstOptIn = prev; }
	GoToDirectFirstScope(const GoToDirectFirstScope&) = delete;
	GoToDirectFirstScope& operator=(const GoToDirectFirstScope&) = delete;
};
// #246: a planner leg (a progress-tracked route: PLEG / both ZLEGs) already holds a walk-step field
// rooted at its current waypoint for the stuck clock. followWaypoints lends it to goTo for the
// waypoint walk, and goTo then aims a chunk along the field (botnav::ZStepField::descend) instead of
// at the straight-line point, which on the near side of a wall lands in a dead-end pocket. Only used
// when goTo's target is the field's origin (within 1 tile).
inline const botnav::ZStepField* s_goToStepField = nullptr;
struct GoToStepFieldScope {
	const botnav::ZStepField* prev;
	explicit GoToStepFieldScope(const botnav::ZStepField* f) : prev(s_goToStepField) { s_goToStepField = f; }
	~GoToStepFieldScope() { s_goToStepField = prev; }
	GoToStepFieldScope(const GoToStepFieldScope&) = delete;
	GoToStepFieldScope& operator=(const GoToStepFieldScope&) = delete;
};
// #246 "[WP_FIELD] 60s": chunks = chunked walks aimed along the field; steer = of those, the field
// tile was more than 3 tiles off the straight-line chunk point (the real route leaves the straight
// line there -- where the old chunker aimed into walls and pockets); miss = a field was lent
// but the bot had no downhill step (straight-line chunk used); rearm = stuck clocks kept alive by
// walking without getting closer (within the step budget); timeouts = planner-leg waypoints still
// skipped on the stuck clock.
inline uint32_t s_wpField60sChunks = 0, s_wpField60sSteer = 0, s_wpField60sMiss = 0, s_wpField60sRearm = 0,
	s_wpField60sTimeouts = 0;
// #198 movement realism (bot_movement.cpp). Engine-side, keyed by guid: no BotState / ABI change.
struct MoveCfg {
	bool shapeEnable = true;
	int32_t turn90 = 6, turn45 = 2, heuristicPct = 125;
	int32_t noiseAmp = 7, noiseScale = 6, noiseHabitPct = 30;
	int32_t diagPct = 25, diagCost = 18;
	int32_t wallPct = 60, wallCost = 5, wallCap = 15, wallCostLow = 3, cornerCost = 15;
	int32_t uturnPct = 60, uturnMinMs = 300, uturnMaxMs = 900;
	int32_t faceNpcPct = 85, faceSpeakerPct = 75, facePlayerPct = 40;
	int32_t doorPausePct = 50, stairPausePct = 40, placeMinMs = 200, placeMaxMs = 700;
	int32_t pauseToPlacePct = 50, placeDeferMaxMs = 6000;
	bool logAll = false;
};
inline MoveCfg s_moveCfg {};
inline int64_t s_moveCfgAtMs = 0;
// One walk = one destination: the per-walk noise salt and the diagonal / wall rolls are drawn when
// a watched bot's goTo target changes (more than 2 tiles) or 60 s after the last draw, so the chunks
// of one journey share them (a re-plan mid-journey does not swap to another side of the plaza).
struct MoveWalk {
	Position target {};
	uint32_t salt = 0;
	bool diag = false;
	bool wall = false;
	int64_t atMs = 0;
};
inline std::unordered_map<uint32_t, MoveWalk> s_moveWalk;
// The last step a bot took (processBot), for the U-turn test.
struct MoveStep {
	int8_t dx = 0, dy = 0;
	int64_t atMs = 0;
};
inline std::unordered_map<uint32_t, MoveStep> s_moveLastStep;
inline std::unordered_map<uint32_t, int64_t> s_moveUturnAtMs;     // last U-turn hesitation (4 s cooldown)
inline std::unordered_map<uint32_t, int64_t> s_movePlaceHoldUntil; // a door / stair stop the next walk issue honours
inline std::unordered_map<uint32_t, int32_t> s_moveDeferredPauseMs; // a mid-street pause moved to the next door / stair
inline std::unordered_map<uint32_t, uint32_t> s_moveGlanced;        // the last player an idle bot turned to
// Always-on 60 s counters, logged as "[MOVE] 60s ..." by the tick loop's 60 s block.
inline uint32_t s_move60sWalks = 0, s_move60sShaped = 0, s_move60sShapeFail = 0, s_move60sDiag = 0, s_move60sWall = 0;
inline uint32_t s_move60sUturn = 0, s_move60sUturnSeen = 0;
inline uint32_t s_move60sFaceNpc = 0, s_move60sFaceSpeaker = 0, s_move60sFacePlayer = 0;
inline uint32_t s_move60sDoor = 0, s_move60sStair = 0, s_move60sDeferred = 0, s_move60sDeferredSpent = 0;
// the matching denominators: watched opportunities that rolled ("x/y" in the [MOVE] 60s line)
inline uint32_t s_move60sFaceNpcSeen = 0, s_move60sFaceSpeakerSeen = 0, s_move60sFacePlayerSeen = 0, s_move60sDoorSeen = 0, s_move60sStairSeen = 0;
// #209: shaped searches skipped by the per-bot miss back-off, and kernel misses per bot (the line
// names the worst bot: the acceptance is a per-bot rate on one unreachable target).
inline uint32_t s_move60sShapeSkip = 0;
inline std::unordered_map<uint32_t, uint32_t> s_move60sShapeFailByBot;
// #210: city-route lane tiles passed over because they sit against a wall while the waypoint
// centre is clear ("laneWall=" in the [MOVE] 60s line), and planner (goto / NPC visit / roam)
// direct routes searched with the watched-bot shape ("plannerShaped=").
inline uint32_t s_move60sLaneWall = 0, s_move60sPlannerShaped = 0;

// Always-on 60 s counters, logged as "[DIRECT_FIRST] 60s ..." by the tick loop's 60 s block.
inline uint32_t s_directFirstHit60s = 0;        // direct search found the whole route
inline uint32_t s_directFirstMiss60s = 0;       // direct search failed -> chunked walk (one wasted search)
inline uint32_t s_directFirstSuppressed60s = 0; // in band + opted in, skipped: the bot missed < 3 s ago
// #228: an authored route's unreachable waypoint, logged as "[WP_NAVFAIL] 60s ..." by the same 60 s block.
// fails = failed searches (each one candidate loop); backoff = ticks that ran no search because the
// waypoint failed < its backoff ago; resume = cursor moved to a nearer walkable waypoint; walk = a
// step-field walk issued; none = nothing walkable from there; skips = waypoints skipped on failures;
// chains = a bot reaching WP_SKIP_CHAIN_WARN consecutive skips on one tile ([WP_SKIP_CHAIN] line).
inline uint32_t s_wpNav60sFails = 0, s_wpNav60sBackoff = 0, s_wpNav60sResume = 0, s_wpNav60sWalk = 0,
	s_wpNav60sNone = 0, s_wpNav60sSkips = 0, s_wpNav60sChains = 0;
// #423: a bot's Player is saved at a hibernate / deactivate only when its persisted state changed since
// the last save we know of (startup load, a re-load from the DB, our own save). bank = bank balance,
// exp = experience, items = a hash of every inventory item (id + count/charges), containers included --
// gold, loot, supplies, a trade. Wake reads the hibernation pool, never the DB, so before #423 nothing
// but a logout wrote a bot's rows: player.cpp skips the hibernate save (perf, fb190f257), the shutdown
// save never sees the pool, and a deactivated bot is re-loaded from those stale rows.
// #434: `items` hashes only what BotEngine::saveSeededItem does not exclude, over the SORTED keys, so it
// no longer depends on container order (a flask or a conjured rune added at slot 0 shifted every item
// after it). itemKeys keeps those keys ((id << 16) | count/charges, sorted) so a save can log WHAT
// changed (`items=+3031:50,-266:1`): round 12 had 73 of 138 `why=items` saves with no logged cause.
struct BotSaveFp {
	uint64_t bank = 0;
	uint64_t exp = 0;
	uint64_t items = 0;
	uint64_t itemsAll = 0; // the same hash with the seeded items in: only feeds the seededOnly counter
	std::vector<uint32_t> itemKeys;
	bool saveFailed = false; // the save this fingerprint would be compared with never reached the DB
};
inline std::unordered_map<uint32_t, BotSaveFp> s_botSavedFp;

// #435 (bot_guild.cpp): a Guild's online list (Guild::membersOnline: Look's "N of them online", guild
// channel, helpers) is filled only by a real login (Player::onCreatureAppear isLogin) and emptied by a
// real logout, and a bot does neither: it is placed by internalPlaceCreature and leaves through
// removeCreature(isLogout=false). This puts a bot Player on its Guild's list exactly when it is in the
// game's player map (g_game().getPlayerByID(id) == player) and off it otherwise. Idempotent (a second
// call changes nothing, a duplicate entry is collapsed), so every wake / hibernate / activate /
// deactivate / reload / guild-apply site just calls it after the change. Returns +1 added, -1 removed,
// 0 already right. Dispatcher thread only.
int botGuildOnlineSync(const std::shared_ptr<Player>& player, const char* site);
// [BOT_SAVE] 60s: hib = async saves queued at hibernate, hibClean = hibernates with nothing to save;
// deact / deactClean likewise at deactivate (a synchronous save, like a real player's logout), with
// deactMsMax the slowest one on the dispatcher.
inline uint32_t s_botSave60sHib = 0, s_botSave60sHibClean = 0, s_botSave60sDeact = 0, s_botSave60sDeactClean = 0;
inline uint64_t s_botSave60sDeactUsMax = 0;
// rebase = activations whose equipBot seeding moved a clean Player's baseline (no save needed).
inline uint32_t s_botSave60sRebase = 0;
// #434: seededOnly = hibernates / deactivates that skipped the save although the bag changed, because
// every change was a seeded item (BotEngine::saveSeededItem): the saves the exclusion avoids.
inline uint32_t s_botSave60sSeededOnly = 0;
// #422: recoverySkippedWps = rows WP_RECOVER jumped over (the cursor's own included); seqKept = rows the
// old nearest-row pick would have skipped and the in-sequence pick walked instead.
inline uint32_t s_wpNav60sSkippedWps = 0, s_wpNav60sSeqKept = 0;
// #248: oracle = searches not run because zSameFloorVerdict proved the waypoint unreachable on this
// floor (the waypoint goes to the off-floor recovery instead); audit = such verdicts checked with a real
// search anyway (1 in WP_ORACLE_AUDIT_EVERY); auditFalse = audits the walker DID solve -- must stay 0;
// held = verdicts not trusted because an action waypoint (door, gate, machete...) is just behind the
// cursor; searchUsMax / searchUs = the slowest / summed failed-search attempt (the #248 acceptance: < 2 ms).
inline uint32_t s_wpNav60sOracle = 0, s_wpNav60sOracleAudit = 0, s_wpNav60sOracleFalse = 0, s_wpNav60sOracleHeld = 0;
inline uint64_t s_wpNav60sSearchUsMax = 0, s_wpNav60sSearchUs = 0;
// #248: oracleRun / oracleRunWps = skip runs over waypoints in another component and the waypoints they
// passed; oracleMsMax = the slowest such attempt (labels + the #228 field walk), the acceptance < 2 ms.
inline uint32_t s_wpNav60sOracleRun = 0, s_wpNav60sOracleRunWps = 0;
inline uint64_t s_wpNav60sOracleUsMax = 0;
// #238: an authored route's waypoint on ANOTHER floor (no walk-on-FC leg from here), logged as
// "[WP_OFFFLOOR] 60s ..." by the same 60 s block. resume = cursor moved to a waypoint on the bot's own
// floor that the step field reaches; hop = a planned floor change toward the waypoint started;
// hopOk / hopFail = such a hop that did / did not change the bot's floor; noplan = the z-planner had
// no route to the waypoint; wait = ticks spent on a deferred plan; skips = waypoints still skipped on a
// z mismatch (the pre-#238 path: 10 calls, ~1.8 s each); skipRun / skipRunWps = fast-forwards after
// WP_OFFFLOOR_NOPLAN_RUN no-route verdicts in a row from one tile, and the waypoints they passed.
// skips >> resume+hop is the regression.
inline uint32_t s_wpOff60sResume = 0, s_wpOff60sHop = 0, s_wpOff60sHopOk = 0, s_wpOff60sHopFail = 0,
	s_wpOff60sNoPlan = 0, s_wpOff60sWait = 0, s_wpOff60sSkips = 0, s_wpOff60sSkipRun = 0, s_wpOff60sSkipRunWps = 0;
// #299: budget = hops past the old flat cap of 4 that a longer plan allowed; budgetOut = waypoints that
// still ran out of hops; fcWalkTo = walk-on floor-change waypoints walked TO, not stepped onto, because
// their floor change leads away from the route (botnavsim fcdir lists them).
inline uint32_t s_wpOff60sBudget = 0, s_wpOff60sBudgetOut = 0, s_wpOff60sFcWalkTo = 0;
// #420: rearm = planned hops given their one attempt past the FC machine's 5-consecutive-failure guard
// (before #420 every one of them was a silent refusal and a z-mismatch skip 1.4 s later); refused = planned
// hops the FC machine still would not start (the same portal re-armed already, or a level-door gate).
// Healthy: refused stays ~0 and every `hop` line is followed by a `hop ok|FAILED` judgement.
inline uint32_t s_wpOff60sHopRearm = 0, s_wpOff60sHopRefused = 0;
// #310: the off-floor recovery's own planner cost. aborts = searches that ran out of their slice; slowPlans =
// zPlanNextHop calls of >= WP_PLAN_SLOW_US (each one alone makes the tick a [PROCBOT_SLOW]); stalled = no-plan
// verdicts that ended the wait because the planner said the search cannot change (why=stalled).
// slowPlans / (hop + noplan) = slow ticks per off-floor recovery.
inline uint32_t s_wpOff60sAborts = 0, s_wpOff60sSlowPlans = 0, s_wpOff60sStalled = 0;
// #130 (review): goToWide's always-on cost, logged as "[WIDE] 60s ..." by the same 60 s block.
inline uint32_t s_wide60sRuns = 0;          // searches that ran
inline uint32_t s_wide60sOk = 0;            // ... and found a route
inline uint32_t s_wide60sFcLeg = 0;         // ... from the FC machine's planned-hop ZLEG
inline uint32_t s_wide60sDeferred = 0;      // per-tick cap reached: not run, not charged
inline uint32_t s_wide60sCooldownSkips = 0; // per-bot cooldown: not run
inline uint32_t s_wide60sMaxPerTick = 0;    // most searches in one tick (cap = 2)
inline int64_t s_wide60sUsMax = 0;
inline std::vector<uint32_t> s_wide60sUs;   // per-search microseconds for the p50 (bounded: 4096 entries)
// #135: the z-planner's cost split, logged as "[ZPLAN_STAT] 60s ..." by the same 60 s block. A plan
// that RAN its search (not deferred, not answered from the negative cache or the abort backoff)
// adds one sample. Search time = total - flood time: the graph search itself (settles x fan-out)
// versus the leg pricer's reachability floods, the two costs the nav-precompute steps attack.
struct ZPlanCost {
	uint32_t totalUs = 0;     // wall time of the whole zPlanFullRoute call
	uint32_t floodUs = 0;     // ... of which spent computing reachability floods (cache misses)
	uint32_t floods = 0;      // floods computed (cache misses)
	uint32_t floodCells = 0;  // cells those floods visited
	uint32_t settles = 0;     // portals settled by the Dijkstra (both passes)
	uint32_t legCalls = 0;    // legCost evaluations (both passes)
	uint32_t legStart = 0, legTarget = 0, legComp = 0, legAdhoc = 0; // ... by pricing branch
	uint32_t hops = 0;
	const char* result = "";  // ok | fail | abort
};
inline ZPlanCost s_zLastPlanCost;           // the last plan that ran (for /cavebot zbench)
// #213: planned hops that landed somewhere else (a stray step onto another FC tile). Cumulative,
// logged by "[ZROUTE]"; per-bot memo of the last one (portal key, ms) bounds the re-plan loop.
inline uint64_t s_fcUnplannedHops = 0;
inline std::unordered_map<uint32_t, std::pair<uint64_t, int64_t>> s_fcUnplannedLast;
inline uint32_t s_zStat60sRuns = 0, s_zStat60sOk = 0, s_zStat60sFail = 0, s_zStat60sAbort = 0;
inline uint32_t s_zStat60sArmed = 0;        // abort backoffs armed
inline uint32_t s_zStat60sShortcut = 0;     // answered without a search: fail-cached / backoff / deferred
inline uint32_t s_zStat60sOracle = 0;       // #138: answered "unreachable" by the component oracle (also in shortcut)
// #310: stallMem = aborts that armed the backoff at once because their exact pair stalled before (no free
// retry); stallOk = remembered stalled pairs that then planned a route (the memory was wrong; must stay ~0).
inline uint32_t s_zStat60sStallMem = 0, s_zStat60sStallOk = 0;
inline uint64_t s_zStat60sLegCalls = 0, s_zStat60sSettles = 0, s_zStat60sAdhoc = 0;
inline uint64_t s_zStat60sTotalUs = 0, s_zStat60sFloodUs = 0;
inline uint32_t s_zStat60sFloods = 0;
inline uint32_t s_zStat60sUsMax = 0;
inline std::vector<uint32_t> s_zStat60sUs;  // per-run microseconds for p50/p99 (bounded: 4096 entries)
// Cumulative reach-cache churn (LocalReach): evictions forced by Z_REACH_CACHE_MAX, and the cost of
// every flood it computed. Read by /cavebot zstat.
inline uint64_t s_zReachEvictions = 0;
inline uint64_t s_zFloodUsTotal = 0, s_zFloodCellsTotal = 0, s_zFloodCountTotal = 0;
inline int64_t s_wideTickStamp = 0;         // s_tickBodyStartMs of the tick s_wideThisTick counts
inline uint32_t s_wideThisTick = 0;
// #125: wakes whose first AI tick has not been seen yet (s_audBot[guid].wakeAtMs != 0). Lets the tick
// loop look for first_act under `watch *` without a per-bot map lookup while nothing is pending.
inline uint32_t s_audFirstActPending = 0;
// #125 (review): a bot that leaves the AI loop (unregister / deactivate / hibernate) before its first
// tick will never close its pending first_act; clear it so the counter cannot drift upwards.
inline void audClearFirstActPending(uint32_t guid) {
	const auto it = s_audBot.find(guid);
	if (it != s_audBot.end() && it->second.wakeAtMs != 0) {
		it->second.wakeAtMs = 0;
		if (s_audFirstActPending > 0) {
			s_audFirstActPending--;
		}
	}
}

[[nodiscard]] inline bool audOn(uint32_t kinds) noexcept {
	return (s_aud.mask & kinds) != 0;
}
// A bot named in the watch list, OR `watch *` for the low-rate kinds in AUD_WATCHALL_KINDS.
[[nodiscard]] inline bool audFor(uint32_t kinds, uint32_t guid) {
	const uint32_t on = s_aud.mask & kinds;
	if (on == 0) {
		return false;
	}
	if (s_aud.watchAll && (on & AUD_WATCHALL_KINDS) != 0) {
		return true;
	}
	return s_aud.watch.contains(guid);
}
// Explicitly NAMED bots only (never `*`): per-tick/per-step work like castLog capture and the
// processBot timer must not run for the whole population.
[[nodiscard]] inline bool audNamed(uint32_t kinds, uint32_t guid) {
	return (s_aud.mask & kinds) != 0 && s_aud.watch.contains(guid);
}

// Record builders (bot_debug.cpp). botAudBegin opens a record in s_audBuf; field helpers append
// to it; botAudEnd closes it. Never interleave two records.
int64_t botAudEpochMs();
void botAudBegin(const char* kind, const BotState* bot);
void botAudEnd();
void botAudFlush();
void botAudStr(const char* key, std::string_view v);
void botAudInt(const char* key, int64_t v);
void botAudPos(const char* key, const Position& p);
void botAudNoteLog(uint32_t guid, const std::string& msg);
void botAudWalkPause(const BotState& bot, bool observed, int32_t ms, uint8_t walkBias, uint32_t nThisRoute, size_t steps,
                     const char* at = "issue");
void botAudPathout(const BotState& bot, const char* outcome, const std::string& route, size_t idx, size_t n,
                   const char* reason, int64_t extra = -1);
void botAudDecide(const BotState& bot, const char* what, std::string_view chosen, int64_t candidates,
                  std::string_view detail = {});
void botAudReroll(const BotState& bot, int roll, int total, const int (&w)[5], bool huntOnCD, bool pzLocked,
                  uint8_t outcome);

// RAII `path` record: armed only for a NAMED watched bot with the path kind on (never `*`), so an
// unwatched call pays audFor() and nothing else. Default result is "unknown"; call
// ok()/result("fail"|...)/skip() before returning. Emitted from the destructor so every return path of the planner is covered.
struct BotAudPathScope {
	const BotState* bot = nullptr;
	const char* planner = "astar";
	const char* res = "unknown"; // every return path must set ok()/result(): a gap shows as "unknown", never as a silent "fail"
	Position src;
	Position dst;
	int32_t arrival = 0;
	int64_t len = -1;
	int64_t expanded = -1;
	uint64_t t0 = 0;
	BotAudPathScope(const BotState* b, const char* pl, const Position& from, const Position& to, int32_t arr) {
		if (b && audFor(AUD_PATH, b->guid)) [[unlikely]] {
			bot = b;
			planner = pl;
			src = from;
			dst = to;
			arrival = arr;
			t0 = botMonoUs();
		}
	}
	BotAudPathScope(const BotAudPathScope&) = delete;
	BotAudPathScope& operator=(const BotAudPathScope&) = delete;
	void ok(const char* pl, size_t n) { planner = pl; res = "ok"; len = static_cast<int64_t>(n); }
	void result(const char* r) { res = r; }
	void skip() { bot = nullptr; }
	// Inline so an unarmed scope (every unwatched goTo) costs a null test, not an out-of-line call.
	~BotAudPathScope() {
		if (bot) [[unlikely]] {
			emit();
		}
	}
	void emit() noexcept; // bot_debug.cpp
};

// Debug-mode dimensions: 15 wide × 11 tall, bot at center (7L/7R, 5U/5D)
inline constexpr int32_t DBG_GRID_HALF_X = 7;

inline constexpr int32_t DBG_GRID_HALF_Y = 5;

inline int64_t s_lastNavEventFlush = 0;

inline constexpr int64_t NAV_EVENT_FLUSH_INTERVAL_MS = 30000; // flush every 30s

inline void flushNavEvents() {
	if (s_pendingNavEvents.empty()) return;
	auto now = OTSYS_TIME();
	if (now - s_lastNavEventFlush < NAV_EVENT_FLUSH_INTERVAL_MS) return;
	s_lastNavEventFlush = now;

	// Aggregate events by natural key (event_type, hunt_script_id, route_town_id, route_type)
	struct AggKey {
		std::string eventType;
		uint32_t huntScriptId;
		int32_t routeTownId;
		std::string routeType;
		bool operator==(const AggKey& o) const {
			return eventType == o.eventType && huntScriptId == o.huntScriptId
				&& routeTownId == o.routeTownId && routeType == o.routeType;
		}
	};
	struct AggKeyHash {
		size_t operator()(const AggKey& k) const {
			size_t h = std::hash<std::string>{}(k.eventType);
			h ^= std::hash<uint32_t>{}(k.huntScriptId) + 0x9e3779b9 + (h << 6) + (h >> 2);
			h ^= std::hash<int32_t>{}(k.routeTownId) + 0x9e3779b9 + (h << 6) + (h >> 2);
			h ^= std::hash<std::string>{}(k.routeType) + 0x9e3779b9 + (h << 6) + (h >> 2);
			return h;
		}
	};
	struct AggValue {
		std::string huntScriptName;
		std::string townName;
		std::string botName;
		std::string context;
		uint32_t count = 0;
	};

	std::unordered_map<AggKey, AggValue, AggKeyHash> aggregated;
	for (const auto& ev : s_pendingNavEvents) {
		AggKey key{ev.eventType, ev.huntScriptId, ev.routeTownId, ev.routeType};
		auto& val = aggregated[key];
		val.count++;
		// Keep the latest event's metadata
		val.huntScriptName = ev.huntScriptName;
		val.townName = ev.townName;
		val.botName = ev.botName;
		val.context = ev.context;
	}

	// Build one async query per aggregated event (typically ~10-20 upserts, not thousands)
	auto& db = Database::getInstance();
	for (const auto& [key, val] : aggregated) {
		std::string eventTypeStr = db.escapeString(key.eventType);
		std::string huntIdStr = std::to_string(key.huntScriptId);
		std::string huntNameStr = db.escapeString(val.huntScriptName);
		std::string routeTownStr = std::to_string(key.routeTownId);
		std::string routeTypeStr = db.escapeString(key.routeType);
		std::string townStr = !val.townName.empty() ? db.escapeString(val.townName) : "NULL";
		std::string botNameStr = db.escapeString(val.botName);
		std::string ctxStr = !val.context.empty() ? db.escapeString(val.context) : "NULL";
		std::string countStr = std::to_string(val.count);

		g_botDatabaseTasks().execute(fmt::format(
			"INSERT INTO `bot_nav_events` "
			"(`event_type`, `hunt_script_id`, `hunt_script_name`, `route_town_id`, "
			"`route_type`, `town_name`, `bot_name`, `context`, `event_count`) "
			"VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}) "
			"ON DUPLICATE KEY UPDATE "
			"`event_count` = `event_count` + {}, "
			"`hunt_script_name` = {}, "
			"`town_name` = {}, "
			"`bot_name` = {}, "
			"`context` = {}, "
			"`last_seen` = CURRENT_TIMESTAMP",
			eventTypeStr,
			huntIdStr, huntNameStr, routeTownStr,
			routeTypeStr, townStr, botNameStr, ctxStr, countStr,
			countStr,
			huntNameStr, townStr, botNameStr, ctxStr
		));
	}
	s_pendingNavEvents.clear();
}

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// Check if any step in a direction list would land on a floor-change tile.
// Only checks FLOORCHANGE/TELEPORT flags — NOT height-based ramps, because many
// valid paths in mountainous terrain (Kazordoon, etc.) pass through height-3 tiles
// without actually triggering z-changes. Height-based z-changes during walks are
// handled by Fix 3 (clear walk queue on unexpected z-change in tick).
// #352: `dirs` is stored last step first (bot_chasecore.hpp); the tiles are visited in walking order.
inline bool hasFloorChangeTileInPath(const Position& start, const std::vector<Direction>& dirs) {
	return botnav::anyWalkTile(start, dirs, [](const Position& p) { return isWalkOnFcTile(p); });
}

// #325 / #420: a cell where a step-in MoveEvent fires for a player: registered on the position, or on an
// action / unique id an item there carries (the same test as the #227 navdump trigger section).
// Item-id registrations (every field, every plain teleport) are not counted here: a plain teleport
// item already sets TILESTATE_TELEPORT, which isWalkOnFcTile sees.
inline bool botIsStepTriggerCell(const Position& p) {
	if (g_moveEvents().hasPosition(p)) {
		return true;
	}
	const auto tile = g_game().map.getTile(p);
	if (!tile) {
		return false;
	}
	auto carries = [](const std::shared_ptr<Item>& it) {
		if (!it) {
			return false;
		}
		const uint16_t aid = it->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID);
		const uint16_t uid = it->getAttribute<uint16_t>(ItemAttribute_t::UNIQUEID);
		return (aid != 0 && g_moveEvents().hasActionId(aid)) || (uid != 0 && g_moveEvents().hasUniqueId(uid));
	};
	if (carries(tile->getGround())) {
		return true;
	}
	if (const auto* items = tile->getItemList()) {
		for (const auto& it : *items) {
			if (carries(it)) {
				return true;
			}
		}
	}
	return false;
}

// May a bot push `target` onto `p`? One filter for every bot push (pushBlockingCreature's monsters, the
// crowd push of players and bots), so the rules cannot drift between copies. First the stock drag's own refusals
// (Game::playerMoveCreature): BLOCKPATH, somebody on the tile, a creature in a PZ / no-PvP zone kept inside it; then
// Tile::queryAdd for this creature (what internalMoveCreature asks: PZ-lock, a monster's PZ / field rules). Then what a
// player would not do to anyone: stairs / holes / teleports, a step-in script cell, a house, a magic field (fire,
// poison, energy), a solid item. A monster never goes into a PZ (Push); a player may, never out of one.
inline bool botPushTileOk(const std::shared_ptr<Creature>& target, const Position& p) {
	const auto t = g_game().map.getTile(p);
	if (!t || !t->getGround() || t->getHouse() || t->hasFlag(TILESTATE_BLOCKSOLID) || t->hasFlag(TILESTATE_BLOCKPATH)
	    || t->hasFlag(TILESTATE_FLOORCHANGE) || t->hasFlag(TILESTATE_TELEPORT) || t->hasFlag(TILESTATE_MAGICFIELD) || t->getCreatureCount() > 0
	    || botIsStepTriggerCell(p)) {
		return false;
	}
	const bool pz = t->hasFlag(TILESTATE_PROTECTIONZONE);
	if (target->getMonster() && pz) {
		return false;
	}
	const auto zone = target->getZoneType();
	if ((zone == ZONE_PROTECTION && !pz) || (zone == ZONE_NOPVP && !t->hasFlag(TILESTATE_NOPVPZONE))) {
		return false; // stock: RETURNVALUE_NOTPOSSIBLE
	}
	return t->queryAdd(0, target, 1, 0) == RETURNVALUE_NOERROR;
}

// #420: keep-distance moves (retreat, kite backtrack, band approach) must never step on a floor change, a
// teleport, or a step-in MoveEvent cell: 2068's retreat near (33183,31193,7) stepped on a MoveEvent
// teleport and landed on z14 (68 tiles away), which broke the whole LEAVING leg. `[CHASE] 60s hazard=`
// counts the moves refused for a MoveEvent cell alone (the FC/teleport part is the old guard).
inline uint32_t s_chase60sHazard = 0;
inline bool hasRetreatHazardInPath(const Position& start, const std::vector<Direction>& dirs) {
	if (hasFloorChangeTileInPath(start, dirs)) {
		return true;
	}
	if (botnav::anyWalkTile(start, dirs, [](const Position& p) { return botIsStepTriggerCell(p); })) {
		s_chase60sHazard++;
		return true;
	}
	return false;
}

// #352 [CHASE] 60 s counters (bot_tick.cpp prints them). trims = combat paths cut to their first steps,
// oldEnd = trims where the old `resize` would have walked other steps, oldHold = decisions in which the
// old band would have held a bot out of its reach, farHold = the same with the band in use (must stay
// 0), noPath = approaches that found no tile to walk to.
inline uint32_t s_chase60sTrims = 0, s_chase60sOldEnd = 0, s_chase60sOldHold = 0, s_chase60sFarHold = 0;
inline uint32_t s_chase60sTicks = 0, s_chase60sNoPath = 0, s_chase60sYield = 0;

// Cuts a combat path to its first `n` steps; returns how many are left.
inline size_t trimChasePath(std::vector<Direction>& dirs, size_t n) {
	if (dirs.size() > n) {
		s_chase60sTrims++;
		if (!std::equal(dirs.end() - static_cast<std::ptrdiff_t>(n), dirs.end(), dirs.begin())) {
			s_chase60sOldEnd++;
		}
		botnav::keepFirstSteps(dirs, n);
	}
	return dirs.size();
}

// One keep-distance positioning decision of a bot `dist` away from its target.
inline void noteHoldBand(int32_t dist, bool los, const botnav::HoldBand& band, int32_t reach, int32_t keepDist, int32_t oldMax) {
	s_chase60sTicks++;
	if (!los || dist <= reach) return;
	if (dist >= keepDist && dist <= oldMax) s_chase60sOldHold++;
	if (band.contains(dist)) s_chase60sFarHold++;
}

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// PERF_INVESTIGATION_2026-05-24 Phase B (2026-06-01): file-scope thread_local for the
// party-cascade flag. Lives outside the class so both wakeBot (which sets/clears it
// around the cascade loop) and shouldGateWake (which reads it to exempt cascade
// members from the density cap) can access it without passing a parameter through
// every interim caller. Dispatcher-thread-only; thread_local is belt-and-braces.
inline thread_local bool s_inPartyCascade = false;
// #463: bots a trade delivery just logged out (guid -> until): wakeBot refuses them the plain proximity
// wake until then (bot_trade.cpp sets it, `/cavebot trade deliveries` prints rewake_held=).
inline std::unordered_map<uint32_t, int64_t> s_tradeRewakeHoldUntil;
inline uint64_t s_tradeRewakeHeld = 0;

// Phase B: per-cluster cap-hit log rate-limiter (5s per cluster centroid). Keyed by
// packed centroid coords. Dispatcher-thread-only; never accessed from elsewhere.
inline std::unordered_map<uint64_t, int64_t> s_lastDensityCapHitLogMs;

// JITTER DIAGNOSTIC (the jitter root-cause analysis §3.4):
// wakeBotsInRadius burst accumulator. Reset at start of each radius call,
// summed by every wakeBot call within. Logged at end of radius if exceeded.
//
// INVARIANT: wakeBotsInRadius is NOT re-entrant — the reset-at-entry would destroy
// the partial state of an outer burst. Current code paths cannot nest (single
// dispatcher thread, no callback chains re-enter wakeBotsInRadius), so this is safe.
// If a future change introduces nesting, switch to a thread-local stack of bursts.
inline int64_t s_wakeBurstAccumMs = 0;

inline int64_t s_wakeBurstMaxSingleMs = 0;

inline uint32_t s_wakeBurstCount = 0;

inline const char* s_wakeBurstCallSite = "proximity";  // set to "teleport" by wakeBotsInRadius

// Player-proximity weighting telemetry (2026-06-15). Reset in the 60s [PROXBIAS] summary.
inline uint64_t s_proxSelNear = 0, s_proxSelMid = 0, s_proxSelFar = 0;   // chosen-candidate tier

inline int64_t s_lastProxBiasLogMs = 0;      // rate-limiter for per-selection [PROXBIAS] logs

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// Per-bot last-movement timestamp for stuck detection (attack blockers after 3s immobile)
inline std::unordered_map<uint32_t, int64_t> s_lastMoveTime;

// Per-bot z-pursuit ATTEMPT timestamp (cooldown between attempts)
inline std::unordered_map<uint32_t, int64_t> s_lastZPursuitTime;

// Tracks last successful floor change per bot: {pre-FC position (old z), post-FC position (new z)}
// Used for z-mismatch recovery: if a route completes on wrong z, bot walks back through the FC
inline std::unordered_map<uint32_t, std::pair<Position, Position>> s_lastFcPositions;

// Periodic heartbeat — last timestamp per bot (for 60s status messages)
inline std::unordered_map<uint32_t, int64_t> s_lastHeartbeat;

// Bug fix: safety nets for stuck detection
inline std::unordered_map<uint32_t, std::pair<uint64_t, int64_t>> s_walkTargetTimer;  // guid → {targetHash, startTime}

inline uint64_t s_proxHuntNearEligible = 0, s_proxHuntNearReserved = 0;  // hunt near-player supply

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------

// Reroll outcome counters (reset each 5-min summary)
inline uint32_t s_rerollDwell = 0, s_rerollPoi = 0, s_rerollPoiFail = 0;

inline uint32_t s_rerollHunt = 0, s_rerollHuntFail = 0, s_rerollTravel = 0, s_rerollTravelSame = 0;

inline uint32_t s_rerollCityWalk = 0, s_rerollTotal = 0;

// #480: idle-stuck safety net (checkIdleStuck, bot_tick.cpp) + the orphan city-route key cleared in
// doActivityReroll. Cumulative since engine load; printed on the 5-min IDLE_SUMMARY line.
inline uint32_t s_rerollOrphanNav = 0, s_idleStuckFired = 0;
// guid -> {start of the current continuous IDLE stretch without a reroll, last IDLE tick seen}.
// A gap longer than IDLE_WATCH_GAP_MS between IDLE ticks (the bot was in another state, or
// hibernated with a lagging virtual tick) starts a new stretch.
struct IdleWatch {
	int64_t sinceMs = 0;
	int64_t lastSeenMs = 0;
	uint32_t streak = 0; // consecutive forced rerolls (reset by an ordinary reroll)
};
inline std::unordered_map<uint32_t, IdleWatch> s_idleWatch;

// BOT_ACTIVITY_PCT telemetry. Every terminal path in doActivityReroll increments exactly one
// of these, so the outcome counters SUM TO s_rerollTotal. The old summary did not: rolls that
// ended in an untelemetered dwell tail simply vanished (measured 40 of 466 missing), which is
// how a 22% bin delivering 0% stayed invisible for months.
inline uint32_t s_rerollParty = 0, s_rerollPartyFail = 0;
// Cumulative-since-load mirrors of the window counters above. Never reset, so the realised
// distribution can be read at any time without waiting for (or racing) a 5-minute flush.
// Index order matches ActOutcome below.
inline uint64_t s_actCum[11] = {0,0,0,0,0,0,0,0,0,0,0};
inline uint32_t s_rerollTravelFail = 0, s_rerollRoundingTail = 0;
// Per-bin ineligibility (bin zeroed BEFORE the roll: hunt/party cooldown, pz-lock).
inline uint32_t s_rerollIneligHunt = 0, s_rerollIneligParty = 0, s_rerollIneligPz = 0;

// Table validity, recomputed on every load/reloadconfig. A bad table must not be a startup log
// line that scrolls away on a 500-bot server -- it stays visible in `/cavebot botcfg` and in the
// 5-minute REROLL summary until it is fixed.
inline bool     s_actTableValid = true;
inline int32_t  s_actTableSum   = 100;
inline bool     s_poiTableValid = true;
inline int32_t  s_poiTableSum   = 100;
inline bool     s_houseTableValid = true;
inline int32_t  s_houseTableSum   = 100;

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
inline constexpr int64_t HEARTBEAT_INTERVAL_MS = 60000;

inline std::unordered_map<uint32_t, int64_t> s_staleWalkStart;   // guid → when stale listWalkDir first detected

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
inline constexpr int32_t RUNE_RANGE = 7;

inline constexpr int32_t RUNE_AOE_MIN_TARGETS = 2;

// Direction to short string for debug logging
inline const char* dirToStr(Direction d) {
	switch (d) {
		case DIRECTION_NORTH: return "N";
		case DIRECTION_EAST: return "E";
		case DIRECTION_SOUTH: return "S";
		case DIRECTION_WEST: return "W";
		case DIRECTION_NORTHEAST: return "NE";
		case DIRECTION_NORTHWEST: return "NW";
		case DIRECTION_SOUTHEAST: return "SE";
		case DIRECTION_SOUTHWEST: return "SW";
		default: return "?";
	}
}

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// Per-bot blocker retry count in WALKING_TO floor change state
inline std::unordered_map<uint32_t, uint8_t> s_fcBlockerRetries;

// Failed approaches to the PLANNED portal, per bot. Separate from s_fcBlockerRetries because a
// blocked path and an unreachable portal need different budgets: see fcGiveUpOnPlannedTrans.
inline std::unordered_map<uint32_t, uint8_t> s_fcPlannedApproachFails;

// Tool item IDs for action system — SHOVEL_ITEM_ID hoisted to bot_engine_impl.hpp
// (the synthetic z-leg in bot_nav.cpp builds a USE_WITH waypoint from it).
inline constexpr uint16_t ROPE_ITEM_ID = 3003;

// --------------------------------------------------------------------------
// Shared engine-wide definitions (Phase 11 module split)
// Hoisted from bot_engine.cpp by tools/botnavsim/module_promote.py.
// `inline` (not `static`) so every engine TU shares ONE instance — a `static`
// here would compile and then silently fork the state per module.
// --------------------------------------------------------------------------
// Status tracking timestamps (outside BotState to avoid ABI change)
inline std::unordered_map<uint32_t, int64_t> s_idleStartTime;     // guid → when bot entered IDLE

// s_travelStartTime already defined at line ~755
// #107 test driver `aipause on`: guids whose 200 ms heal/supply/support slot is held too, so a
// test can kill the bot (aiPaused alone keeps healing on purpose: death pause, spawn safety).
inline std::unordered_set<uint32_t> s_testNoDefense;
inline std::unordered_map<uint32_t, int64_t> s_partyStartTime;    // guid → when bot joined party

// ============================================================================
// #78/#79 bot guilds: what the sides helpers read (bot_guild.cpp fills them from the reconciled
// snapshot). `inline`: ONE copy across the engine TUs. Empty = feature off or not reconciled yet,
// and then every relation is neutral.
// ============================================================================
struct BotGuildSide {
	std::string name;
	std::string alliance; // "" = no alliance
};
inline std::unordered_map<uint32_t, BotGuildSide> g_botGuildSides; // managed guild id -> side
inline std::unordered_map<uint32_t, uint32_t> g_botGuildOfBot; // bot guid -> managed guild id (DB truth, hibernated too)
// ally / enemy / neutral between two players (bots by guid, real players by their Guild object).
botguild::Relation botGuildRelation(const std::shared_ptr<Player>& a, const std::shared_ptr<Player>& b);
// Same, by guid. A guid that is not a bot in a managed guild is neutral (works for hibernated bots).
botguild::Relation botGuildRelation(uint32_t guidA, uint32_t guidB);
// #81 (bot_guild_player.cpp): bot guid -> the PLAYER guild it is a member of (DB truth of the last poll;
// filled only while `/cavebot guilds players` is on). Same guild = ally in botGuildRelation, so a bot never
// PKs its real guildmates; it is neutral to everyone else (player guilds have no alliance key).
inline std::unordered_map<uint32_t, uint32_t> g_botPlayerGuildOfBot;
// Any side data at all (bot guilds reconciled, or bots in player guilds): false = every relation neutral.
inline bool botGuildSidesActive() {
	return !g_botGuildSides.empty() || !g_botPlayerGuildOfBot.empty();
}
// The guild a bot belongs to for the sides: its managed bot guild, else its player guild, else 0.
inline uint32_t botSideGuildOf(uint32_t guid) {
	if (const auto it = g_botGuildOfBot.find(guid); it != g_botGuildOfBot.end()) {
		return it->second;
	}
	const auto pt = g_botPlayerGuildOfBot.find(guid);
	return pt != g_botPlayerGuildOfBot.end() ? pt->second : 0;
}

class BotEngine : public IBotEngine {
public:
	// Declared FIRST because zReachCache_ below uses it, and a member's TYPE must already be
	// known at its point of declaration. Public because bot_zgraph.cpp's anonymous-namespace
	// LocalReach shares the engine's flood cache by pointer and must name this type.
	using ZReachSet = std::shared_ptr<const std::unordered_set<uint64_t>>;
	// #139 D-real: the planner's floods are walk-step fields (botnav::ZStepField), not sets.
	using ZStepPtr = std::shared_ptr<const botnav::ZStepField>;

private:

	// NPC approach-tile claims (Phase 8). Members so every module sees the same
	// reservations — a per-TU copy would let two modules hand out the same tile.
	std::unordered_map<uint64_t, ApproachReservation> s_approachReservations;
	uint32_t s_approachOverflow = 0; // times every proper tile was taken (queueing at a counter)

	// Route/graph state shared by the hunt + nav modules (Phase 11: members, not
	// file-scope statics — a per-TU copy would fork this state between modules).
	uint32_t s_graphHopSum = 0;
	uint32_t s_graphMultiHopCount = 0;
	// BOT_ROUTE_SPLICE telemetry. Class members, deliberately: a file-scope `static` in this
	// header gives every TU its own copy, so bot_data.cpp would increment one and bot_tick.cpp's
	// periodic block would read another and report zero forever.
	uint32_t s_routeSpliceRoutes = 0;
	uint32_t s_routeSpliceWpsSaved = 0;
	// key "<townId>|<src>[>mid]>dst" -> spliced waypoints. Only routes that CHANGED are stored.
	std::unordered_map<std::string, std::vector<Waypoint>> routeSpliceCache_;
	// Same keys, for routes evaluated and found to need no splice. Distinguishes "nothing to do"
	// from "not evaluated yet", which matters for lazily-evaluated multi-hop chains: without it an
	// unspliceable chain would re-run its gates on every single route start.
	std::unordered_set<std::string> routeSpliceClean_;
	// BOT_TRAVEL_ARRIVE_MIX: townId -> what a landing bot may be sent to. Rebuilt on every load.
	struct TravelArriveTargets {
		std::vector<std::string> shops;   // ammo, bank, food, loot*, potions, runes, tools, trainer(s)
		std::vector<std::string> others;  // gates, exits, quarters, towers, bridge, …
	};
	std::unordered_map<uint32_t, TravelArriveTargets> travelArriveTargets_;
	// Realised arrival-class split, for the periodic telemetry. Class members, not file-scope
	// statics: a static in this shared header forks per TU, so bot_travel.cpp would increment one
	// copy and bot_tick.cpp's telemetry block would read another and report zero forever.
	uint32_t s_arriveDepotCount = 0;
	uint32_t s_arriveTempleCount = 0;
	uint32_t s_arriveShopCount = 0;
	uint32_t s_arriveOtherCount = 0;
	uint32_t s_arriveFallbackCount = 0; // rolled non-depot, but nothing resolved -> fell back
	std::unordered_map<uint32_t, std::string> s_lastRouteSource;
	std::unordered_map<uint32_t, std::pair<size_t, int64_t>> s_routeProgress;
	struct RouteWaypointTimer {
		uint32_t first = 0;
		int64_t second = 0;
		Position target {};
		int32_t bestDistance = -1;
		// #222: progress-tracked routes measure "closer" in walk steps to the waypoint (a flood from
		// it on the bitmap, shared through zReachCache_), not Chebyshev. A detour that first walks
		// AWAY from a stair 19 tiles off (the Thais temple's 66-step one) is progress all the way.
		ZStepPtr steps;
		// #246: walking counts as progress. followWaypoints sees a progress-tracked route only on the
		// ticks its walk queue is empty, so it learns how far the bot walked from where it stood then
		// (lastPos) and how many steps it had queued (queued). Steps walked without beating
		// bestDistance add to walkNoGain; while that stays within the step budget the clock re-arms,
		// so a bot walking the long way out of a pocket is not "stuck". Standing still never re-arms.
		Position lastPos {};
		uint32_t queued = 0;
		int32_t walkNoGain = 0;
	};
	std::unordered_map<uint32_t, RouteWaypointTimer> s_routeWpTimer;
	// #222: walk-step field from `origin` (same rules and cache as the planner's floods); null when the
	// graph is not built. Distance of a position = field->stepsTo(pos).
	ZStepPtr zWalkStepsFrom(const Position& origin);
	// #229: the first city route a bot starts after a wake resumes at the waypoint it can WALK to
	// soonest (step field from the bot), not at wp0. wakeBot clears the route, so a TRAVELING bot
	// woken mid-journey restarted `boat~depot` from the boat; on a folded route (Issavi's two lanes
	// split by a wall) it then skip-chained the far lane's waypoints. Keyed guid -> wake time.
	std::unordered_map<uint32_t, int64_t> s_routeResumeAfterWake;
	void resumeCityRouteAfterWake(BotState& bot);
	// Post-action waypoint hold: guid -> time the bot may resume walking. Written by
	// followWaypoints (bot_waypoint.cpp) AND by handleActionWaypoint (bot_tick.cpp) — which is
	// why it is a member and not a function-local static: NPC_INTERACT's greet-and-wait is set
	// from the latter and read by the former.
	std::unordered_map<uint32_t, int64_t> s_actionWpPauseUntil;

	// NPC_INTERACT approach clock: guid -> {packed waypoint position, first-attempt time}.
	//
	// Keyed by POSITION, not by waypoint index, and deliberately NOT reusing s_routeWpTimer.
	// That map is keyed by guid alone and only resets when its stored index differs from the
	// current one — but bot.huntWaypointIdx is reset to 0 by every beginHuntPhase and the map is
	// never erased on a phase transition (only on a new city route, a global-timeout abort, or
	// route completion). So a bot interrupted at index 0 leaves a stale {0, oldTimestamp} that
	// the next phase starting at index 0 silently inherits. Reading elapsed time from it would
	// let the grace below fire on the very first tick, greeting without ever walking — the exact
	// inversion of what it exists to prevent.
	std::unordered_map<uint32_t, std::pair<uint64_t, int64_t>> s_npcApproachStart;

	// #401: NPC ride on a hunt leg (an `npc_travel` row, see botIsNpcTravel). The dialog is the town
	// travel's (bot_travel.cpp at_boat): "hi", a 3-10 s read, the destination keyword, 2-4 s, "yes",
	// 1-2 s, then the outcome. The NPC's own travel moving the bot = ok; otherwise the engine boards it
	// to the row's `to` (the fare, a quest-gated captain or an absent NPC never strands a leg, exactly
	// as town travel boards after its talk) and the line says fail why=. Members, not statics: read and
	// written by followWaypoints (bot_waypoint.cpp) and cleared by beginHuntPhase (bot_hunt.cpp).
	struct NpcRide {
		uint64_t key = 0;     // packPosU64 of the ride row
		uint8_t step = 0;     // 0 = not started, 1 = "hi" said, 2 = destination said, 3 = "yes" said
		int64_t startMs = 0;  // "hi"
		int64_t nextMs = 0;   // next dialog step
		int64_t lastMs = 0;   // last step taken: a dialog idle past NPC_RIDE_STALE_MS starts over
		Position dock;        // where the bot stood when it said "hi"
		bool npcSeen = false; // the named NPC was within talk range at "hi"
	};
	std::unordered_map<uint32_t, NpcRide> s_npcRide;
	// guid -> {ride row key, time} of the ride the bot last completed. A ride row the cursor passed
	// without completing (any skip path) is boarded at the top of the waypoint loop.
	std::unordered_map<uint32_t, std::pair<uint64_t, int64_t>> s_npcRideDone;
	uint64_t npcRideOk_ = 0;      // [HUNT_NPC_TRAVEL] totals since engine load
	uint64_t npcRideFail_ = 0;
	uint64_t npcRideVirtual_ = 0; // rides the hibernated twin passed (index walk, no dialog)
	enum class NpcRideStep : uint8_t { PENDING, DONE };
	// Drives one ride row the follower has arrived at. PENDING = still talking (the hold is set);
	// DONE = the bot is across (by the NPC or boarded), bot.currentPos/lastPos already updated.
	NpcRideStep stepNpcRide(BotState& bot, const std::shared_ptr<Player>& player, const Waypoint& row,
		size_t idx, size_t n, const std::string& logPrefix);
	// The [HUNT_NPC_TRAVEL] outcome. why == nullptr = the NPC moved the bot (ok); else the engine
	// boards it to the row's `to` when `board` (fail why=... then=board). Marks the row done.
	void finishNpcRide(BotState& bot, const std::shared_ptr<Player>& player, const Waypoint& row, size_t idx,
		size_t n, const std::string& logPrefix, const char* why, bool board);
	// After a ride: when the bot landed on a floor the next row is not on (a level- or quest-dependent
	// landing), move the cursor to the first of the next NPC_RIDE_RESUME_ROWS rows on the landing floor
	// that the bot can walk to. Logs [HUNT_NPC_TRAVEL] resume.
	void resumeAfterNpcRide(BotState& bot, const std::vector<Waypoint>& waypoints, size_t& waypointIdx,
		const std::string& logPrefix);
	// The hibernated twin (bot_tick.cpp): rows [oldIdx, newIdx) were walked by index this tick; a ride
	// among them snaps the bot to its landing when the index stops right after it.
	void virtualPassNpcRides(BotState& bot, const std::vector<Waypoint>& wps, size_t oldIdx, size_t newIdx, const char* leg);
	static constexpr int64_t NPC_RIDE_STALE_MS = 30000;
	static constexpr size_t NPC_RIDE_RESUME_ROWS = 12;

	// ---- TRUE MULTI-FLOOR: portal graph + z-route planner state ----
	// Members (not file-scope statics in the shared header) so all engine TUs
	// share ONE instance — the Phase-11 rule.
	botnav::ZPortalGraph zGraph_; // whole-map portal graph, built in loadHuntData
	bool zGraphReady_ = false;
	// Per-floor connected-component id for every portal ANCHOR (pos and landing), keyed by
	// botTileKey. Built alongside zGraph_ by flood-filling one floor at a time and projecting
	// the result down to just the anchors on that floor — the per-tile label map is transient
	// and freed before the next floor, so peak memory is one floor's walkable cells rather than
	// the whole map (~18M cells in a sparse coordinate space would need a hash map, ~700MB-1GB
	// resident, which is exactly the RAM the non-materializing sector sweep exists to avoid).
	//
	// This is what makes portal SELECTION correct. With a Chebyshev-only leg model the planner
	// happily picked stairs 7 tiles away whose landing was 65 tiles from the target in a
	// DISCONNECTED region of that floor, over the ladder 48 tiles away that actually connects
	// (proven live: Thais temple -> boat/Captain Bluebear).
	//
	// Component ids are LOCAL to a floor and must never be compared across z — legCost only
	// ever compares same-z positions, which planZRoute guarantees.
	std::unordered_map<uint64_t, uint32_t> zPortalComponent_;
	// Tile keys of every FORCE-PLACED portal landing (see ZPortal::landingForced). These were
	// never validated walkable, so the planner must test the exact tile rather than let
	// zLabelOf/LocalReach fall back to an 8-neighbour lookup — that fallback is correct for a
	// portal's SOURCE tile (a stair never floods through itself; you stand beside it) but for an
	// unvalidated landing it would borrow a neighbour's verdict and call a wall reachable.
	std::unordered_set<uint64_t> zForcedLandings_;

	// ---- Shared reachability-flood cache ----
	// The ~30ms cost of a cross-floor plan is almost entirely the END-leg flood (measured:
	// startFlood=16132 cells from the Thais temple, targetFlood=188 from an enclosed room). A
	// flood is a pure function of (origin tile, radius) and the map — it does NOT depend on which
	// bot asked, nor on that bot's portal blacklist — so it is safe to share across every bot.
	// One bot paying 30ms to leave the temple means the next 200 bots leaving the same temple pay
	// nothing.
	//
	// Deliberately caching the FLOOD rather than the finished route: a route also depends on the
	// per-bot exclusions (blacklist, just-used-portal guard), so a shared route cache would hand
	// one bot a plan that is invalid for another. The flood has no such coupling.
	// #139 D-real: entries are walk-step fields (~52 KB each at radius 80) since the planner prices legs
	// in steps; roam keeps its own set-based cache (roamReachCache_).
	std::unordered_map<uint64_t, std::pair<ZStepPtr, int64_t>> zReachCache_; // originKey -> {field, expiry}
	uint64_t zReachHits_ = 0, zReachMisses_ = 0;
	std::unordered_map<uint64_t, int64_t> s_zPortalBlacklist; // botTileKey(portal pos) -> expiry (OTSYS_TIME ms)
	// guid -> {portal tile key, expiry}: the portal this bot most recently traversed. The same-z
	// graph fallback must not immediately re-take it, or the bot ping-pongs across one staircase
	// (observed: z7->z6->z7->z6 on (32361,32243) until the stale-target timeout fired). Per-bot
	// and short-lived, so it never quarantines a portal for anyone else.
	std::unordered_map<uint32_t, std::pair<uint64_t, int64_t>> s_zLastPortalUsed;
	std::unordered_map<uint32_t, ZPlannedHop> s_plannedFc; // guid -> hop the FC machine should execute
	// 5-min summary counters ([ZROUTE] line)
	uint32_t s_zPlanOk = 0, s_zPlanFail = 0, s_zHopOk = 0, s_zHopFail = 0, s_zLegWalks = 0;
	// #130: planner-leg wide escalations (goToWide: PLEG, both ZLEGs) that ran and found / did not find
	// a route. A cooldown skip runs no search and counts in neither.
	uint32_t s_legWideOk = 0, s_legWideFail = 0;
	// #130 review R2-1: the LAST goToWide call was deferred by the per-tick cap -- no search ran, so
	// "no path" is unknown, not false. Set only on a cap deferral (a cooldown skip is a real "not
	// now" after a miss and keeps the ordinary fail path); cleared at the top of every call.
	bool lastWideDeferred_ = false;
	// How the LAST zPlanFullRoute call ended (#116 review). zPlanFullRoute still returns a bool, so
	// callers that must tell "not yet" (out of time: the tick-budget deferral, a mid-search abort,
	// the abort backoff) from "no route" read this right after the call. Single-threaded: tick()
	// runs on the dispatcher only.
	enum class ZPlanResult : uint8_t { OK, FAIL, FAIL_CACHED, DEFERRED, ABORTED, BACKOFF, NOT_READY };
	ZPlanResult lastZPlanResult_ = ZPlanResult::FAIL;
	bool lastZPlanWasWait() const {
		return lastZPlanResult_ == ZPlanResult::DEFERRED || lastZPlanResult_ == ZPlanResult::ABORTED
			|| lastZPlanResult_ == ZPlanResult::BACKOFF;
	}
	// True when THIS call armed a real abort backoff (the pair stopped converging), as opposed to
	// an abort that still gets a free retry. planScopedWalk gives up on the former.
	bool lastZPlanBackoffArmed_ = false;
	// #310: the last zPlanFullRoute was an abort, or a backoff answer, for a pair whose search cannot
	// change: the abort computed no new flood (the whole slice went into the search over cached floods),
	// or the exact pair stalled before (bot_zgraph.cpp ZStallEntry). Waiting for a retry is pointless;
	// recoverOffFloorWp ends its wait on it. Never set by a deferral or a free-retry abort.
	bool lastZPlanStalled_ = false;
	bool lastZPlanGateRefused_ = false; // #344: the last zPlanFullRoute refused its target for a level gate
	// #389 round 4: the last zPlanFullRoute failed with a verdict that holds for every bot (search
	// exhausted with nothing excluded for this bot, or the oracle). Town picks cache only those "no"s.
	bool lastZPlanCleanFail_ = false;
	// #389 round 5: the last zPlanFullRoute failed because it ran out of settles (maxExpansions): unknown.
	bool lastZPlanCapHit_ = false;
	// #389 round 5: when > 0, the settle cap of a search (town-pick searches, TOWN_PICK_MAX_SETTLES).
	uint32_t zPlanMaxExpansionsOverride_ = 0;
	// #389 round 5: when set, an admin-slice search (zAdminSliceMode_) keeps its state here instead of
	// zAdminResume_ / zAdminScratch_ (the town-pick search; never an admin job's).
	botnav::ZPlanResume* zSliceResume_ = nullptr;
	botnav::ZPlanScratch* zSliceScratch_ = nullptr;
	// planScopedWalk WAITING on a short cold-cache deferral/abort instead of walking (#116 review).
	// startMs bounds the total wait for one target (Z_PLAN_WAIT_MAX_MS); untilMs keeps doIdle's
	// wedged-walk detector quiet between ticks. Cleared on retarget (target mismatch), on a plan
	// that succeeds, by clearPlannerWalk and by forceDeactivateBot.
	struct ZPlanWait {
		Position target {};
		int64_t startMs = 0;
		int64_t untilMs = 0;
		// Tombstone (#116 review 3): the cap expired for this target. Later calls for the SAME target
		// give up at once instead of starting a fresh 12 s wait after each 3-strike cycle, so the
		// total wait per target is a hard Z_PLAN_WAIT_MAX_MS. Cleared by a retarget, a plan that
		// lands, clearPlannerWalk or forceDeactivateBot.
		bool gaveUp = false;
	};
	std::unordered_map<uint32_t, ZPlanWait> s_zPlanWait;
	static constexpr int64_t Z_PLAN_WAIT_MAX_MS = 12000;
	bool zPlanWaiting(uint32_t guid) const {
		auto it = s_zPlanWait.find(guid);
		return it != s_zPlanWait.end() && OTSYS_TIME() < it->second.untilMs;
	}
	// One-shot planner tracing: when set, zPlanFullRoute's legCost logs every leg it prices with
	// the branch that decided it ([ZLEGCOST]). Diagnostic only — set by `/cavebot zplan ... -v`
	// around a single call, never left on (it is O(legs) log lines per plan).
	bool zPlanTrace_ = false;
	// #135 /cavebot zbench: skip the negative-cache probe so a replayed failing pair is searched, not
	// answered as fail-cached. Admin-only, set and cleared around each benchmark call.
	bool zPlanBenchNoNeg_ = false;
	// #139 D0: precomputed same-floor portal adjacency (bot_zcore.hpp ZPortalAdjacency), rebuilt from
	// the graph + component labels on every graph load (not persisted, so no ZCACHE_VERSION change).
	// zPlanUseAdj_ selects the kernel: true = planZRouteAdj (default), false = the reference
	// planZRoute. Admin-switchable (`/cavebot zkernel adj|ref`) for A/B and parity; never persisted.
	botnav::ZPortalAdjacency zAdj_;
	botnav::ZPlanScratch zScratch_;
	std::vector<uint8_t> zAdjLandingForced_, zAdjPosForced_; // per portal: end is a force-placed landing
	bool zPlanUseAdj_ = true;
	// #139 D-real: walk steps of every plain adjacency entry (parallel to zAdj_.to; 0xFFFF = the walk
	// leaves the legMax window although both ends share a component -> a lower-bound price). Built from
	// one bitmap flood per landing (seconds for the whole graph), so persisted in the zcache (v14) and
	// reused when the adjacency it was computed for is unchanged (zAdjStepsKey_ = entry count + hash).
	std::vector<uint16_t> zAdjSteps_;
	uint64_t zAdjStepsKey_ = 0;
	std::vector<uint16_t> zAdjStepsCached_; // read from the zcache, consumed by buildZAdjacency
	uint64_t zAdjStepsCachedKey_ = 0;
	bool zAdjStepsComputed_ = false; // this load computed them (so the cache needs rewriting)
	// Leg price for a same-component pair from the steps table: 10 * steps, or the lower bound.
	static int32_t zStepsCost(uint16_t steps, int32_t cheb) {
		return steps != 0xFFFF ? 10 * static_cast<int32_t>(steps) : 10 * std::max(cheb, 2 * Z_LEG_MAX - cheb);
	}
	// The steps table entry for the leg landing(a) -> pos(b): >= 0 steps, -1 the 0xFFFF marker,
	// -2 no such entry (the reference kernel then floods). For the reference kernel's interior legs.
	int32_t zInteriorStepsLookup(const Position& a, const Position& b) const;
	std::unordered_map<uint64_t, uint32_t> zLandingToPortal_;
	void buildZAdjacency();
	// #213: forget one bot's z-plan HISTORY (anti-ping-pong justUsed guard, per-bot negative and
	// abort-backoff entries, planned hop / leg / wait) after a position discontinuity. Returns true
	// when something was dropped. See bot_zgraph.cpp.
	bool zForgetBotPlanHistory(uint32_t guid, const char* reason);
	std::string zParity(uint32_t samples);
	// #137 B: static flood-passability bitmap (bot_zcore.hpp ZPassBitmap), built in the zgraph sweep
	// and persisted in the zcache (v12). Read by the planner floods and the component pass only.
	botnav::ZPassBitmap zPass_;
	// `/cavebot zpass parity [z]`: diff the bitmap against the live zFloodPassableAt over every present
	// cell (admin, synchronous; z < 0 = all floors).
	std::string zPassParity(int32_t onlyZ);
	// #138 C': whole-map component labels (persisted, ZCACHE v13) and the negative-only connectivity
	// oracle over them (rebuilt at every graph load from the labels + the portals, not persisted).
	botnav::ZCompLabels zLab_;
	botnav::ZCompOracle zOracle_;
	bool zOracleOff_ = false; // admin: `/cavebot zoracle off|on` (and zoracle's own A/B), never persisted
	uint64_t s_zOracleUnreach = 0;
	void buildZOracle();
	// 0 = no verdict (unlabelled end), 1 = maybe reachable (search it), 2 = provably unreachable.
	int zOracleVerdict(const Position& from, const Position& target) const;
	// #248: the same question on ONE floor, read off the per-floor component labels: 1 = the flood joins
	// `from` (or its first passable neighbour) and `target` or a neighbour of it; 2 = every passable cell
	// around `target` is in another component of this floor, so no same-floor search can reach it; 0 = no
	// verdict (other floor, unlabelled, nothing passable). The flood is a superset of the walker (doors
	// open, creatures and house rights ignored), so 2 is exact for the static map -- `botnavsim wpreach`
	// checks it against the walker. Only a map change at runtime (a gate, grass, a lever) can make it wrong.
	int zSameFloorVerdict(const Position& from, const Position& target) const;
	// `/cavebot zoracle [N]`: N sampled pairs, oracle verdict vs the planner with the oracle off.
	std::string zOracleCheck(uint32_t samples);
	// #135 /cavebot zstat census (~1-2 s of work on the full map; tick-sliced since #224).
	std::string zCensus();

	// ---- #224: tick-sliced admin nav jobs ----
	// zparity / zoracle / zpass parity / zstat census / zbench used to run synchronously inside the
	// command handler: `zparity 30` froze the dispatcher for 67 s (the reference kernel costs ~1.1 s
	// per plan since D-real). They now queue a job; BotEngine::tick runs one Z_ADMIN_SLICE_MS slice of
	// it per tick (last, after every bot), so the game loop is never held longer than one slice plus
	// the one indivisible unit in flight (a single reach flood, <= ~25 ms cold). One job at a time.
	// The result goes to the journal and to `/cavebot zjob` (also `zjob cancel`).
	struct ZAdminJob {
		std::string name;
		// Runs work until `deadlineMs` (botnav::zSteadyMs clock) and returns true when finished,
		// with the report in `result`.
		std::function<bool(int64_t deadlineMs)> step;
		std::string result;
		int64_t startedMs = 0;
		uint32_t slices = 0;
		uint64_t workUs = 0;
		uint32_t maxSliceUs = 0;
		uint32_t maxSliceCpuUs = 0; // thread CPU of the worst slice: wall minus this = preemption
		std::string progress; // updated by step (shown by `zjob`)
	};
	static constexpr int64_t Z_ADMIN_SLICE_MS = 4;
	std::unique_ptr<ZAdminJob> zJob_;
	std::string zJobLast_;
	std::string zJobStart(std::unique_ptr<ZAdminJob> job);
	void zJobTick();
	std::string zJobCommand(const std::string& arg);
	std::string zBenchStart(const Position& from, const Position& to, int runs, bool cold);
	// #140: `/cavebot dumpnav world [file]` -- the whole map as a v3 sparse navdump (a job too).
	std::string navDumpWorldStart(const std::string& path);
	// One slice of an admin plan (forGuid 0, no negative cache, blacklist ignored so both kernels of a
	// parity pair see the same graph). Both kernels resume their Dijkstra across slices
	// (zAdminResume_; the adjacency kernel's per-portal state in zAdminScratch_, never the live
	// zScratch_). Returns 1 = route, 0 = no route, -1 = not finished (call again next slice with the
	// same pair). `acc` accumulates the cost split over the slices of this plan.
	int zAdminPlanSlice(const Position& from, const Position& to, std::vector<botnav::ZRouteHop>& hops, bool useAdj,
		int64_t deadlineMs, ZPlanCost& acc);
	bool zAdminSliceMode_ = false;   // set only inside zAdminPlanSlice
	int64_t zAdminDeadlineMs_ = 0;
	bool zAdminAborted_ = false;     // the last admin slice stopped on its deadline
	botnav::ZPlanResume zAdminResume_;
	botnav::ZPlanScratch zAdminScratch_; // the adjacency kernel's state for a resumed admin search
	std::pair<const void*, size_t> zJobGraphTag_ { nullptr, 0 }; // the graph the job's indices refer to

	// Teleport-fallback KPI (Phase 8 increment 3). Member, not a file-scope static — see the
	// BOT_TELEPORT macro comment above this class.
	std::unordered_map<std::string, uint32_t> teleportSites_;
	inline void botCountTeleport(const char* site) {
		teleportSites_[site]++;
	}
	// #391: the ONE engine teleport of a bot (BOT_TELEPORT, rescueTeleport and its deferred jump, the bed
	// wake). Counts the site, drops the bot's walk in flight (botDropWalkForTeleport), then jumps. A
	// non-bot thing jumps unchanged. Defined in bot_realism.cpp next to rescueTeleport.
	ReturnValue botEngineTeleport(const char* site, const std::shared_ptr<Thing>& thing, const Position& dest,
		bool push = true, uint32_t flags = 0);
	// Queued steps + walk event, the pending walk-pause replay (it would re-issue the old steps), the
	// mid-walk observed roll and the desync track: the walk the bot had is over once it jumps.
	void botDropWalkForTeleport(const std::shared_ptr<Player>& player);
	// #391 telemetry: [TP_WALK] per 5 min (bot_tick.cpp, next to [NAV_TELEPORT_FALLBACK]) and a
	// [TP_WALK] stale line when doIdle clears a stale queue within TP_WALK_STALE_WINDOW_MS of an
	// engine teleport. stuck=1 there (the bot never left the landing tile) is the #391 signature.
	struct TpWalkStats {
		uint32_t teleports = 0;   // engine teleports of a bot
		uint32_t dropped = 0;     // ... that had a walk queue to drop
		uint32_t steps = 0;       // queued steps dropped
		uint32_t pauses = 0;      // pending walk-pause replays cancelled
		uint32_t residual = 0;    // a queue present right AFTER the jump (should stay 0)
		uint32_t staleClears = 0; // doIdle "Clearing stale walk queue", all bots
		uint32_t staleAfterTp = 0; // ... on the landing tile of an engine teleport (#391 acceptance: 0)
	};
	TpWalkStats tpWalk5m_;
	struct LastEngineTp {
		int64_t ms = 0;
		Position landing;
		const char* site = ""; // __func__ / a literal: static storage
	};
	std::unordered_map<uint32_t, LastEngineTp> lastEngineTp_; // guid -> its last engine teleport
	static constexpr int64_t TP_WALK_STALE_WINDOW_MS = 360000; // 6 min: past the 5-min journey timeout

	// Debug overrides for the Adventurer's-Stone trip (set via /cavebot advstone ...).
	// Members, not file-scope statics: as statics in a shared header each engine TU
	// would get its own copy and the override would not be seen by the module that reads it.
	uint8_t s_forceAdvStoneNextMode = 0;
	uint16_t s_forceAdvStoneNextWeapon = 0;

	// ---- Phase 11 module split: state shared across engine translation units ----
	// These were file-scope statics. Once the engine spans several TUs a `static` would give each
	// TU its OWN copy, silently forking the state; as members they are shared automatically through
	// this header, and since this header is NOT the ABI boundary (bot_engine_interface.hpp is),
	// adding members here is still not an ABI change.
	// PERF STRESS HARNESS: continuous tick telemetry for the whole measurement window.
	// A BotEngine member (not a file-scope inline) so a /cavebot reload builds a fresh engine
	// and therefore a fresh window -- no stale counters can survive a reload and silently
	// contaminate the run that follows.
	BotPerfStats botPerf_;

	// Clear every probe flag and unpin. Idempotent, and called from three places on purpose:
	// the harness `finally` block, engine construction, and /cavebot reload -- a crashed run must
	// never be able to leave the live world with permanent fake observers holding bots awake.
	//
	// Iterates bots_ rather than g_game().getPlayers() because a hibernated bot is NOT in the
	// online player map; its Player is held by hibernationPool_ and reached through the BotState
	// weak_ptr. Falling back to the pool directly covers the case where playerRef was reset.
	size_t clearAllProbeBots() {
		const size_t n = s_probeBots.size();
		for (uint32_t guid : s_probeBots) {
			std::shared_ptr<Player> pl;
			if (auto it = guidToIndex_.find(guid); it != guidToIndex_.end()) {
				pl = bots_[it->second].getPlayer();
			}
			if (!pl) {
				if (auto pit = hibernationPool_.find(guid); pit != hibernationPool_.end()) {
					pl = pit->second;
				}
			}
			if (pl) {
				pl->setSyntheticCastViewers(0);
			}
			s_debugPinned.erase(guid);
		}
		s_probeBots.clear();
		debugIsolateAfterUnpin(0, "probe clear");
		return n;
	}

	BotCacheStat botCacheStats_[static_cast<size_t>(BotCacheId::COUNT)] {};
	inline void botCacheHit(BotCacheId id) {
		botCacheStats_[static_cast<size_t>(id)].hits++;
	}
	inline void botCacheMiss(BotCacheId id, uint64_t us) {
		auto& st = botCacheStats_[static_cast<size_t>(id)];
		st.misses++;
		st.totalUs += us;
		if (us > st.worstUs) {
			st.worstUs = us;
		}
	}
	// guid -> {pauseStartMs, pauseDurationMs} for the observed mid-walk pause.
	std::unordered_map<uint32_t, std::pair<int64_t, int64_t>> walkPauseInfo_;

	// guid -> mount roll for this session. `wants` is the botMountChancePct coin flip,
	// `mountId` the model drawn from the bot's owned catalog; both are re-drawn only on a
	// genuinely new session (see MOUNT_REROLL_MIN_INTERVAL_MS). Engine-internal on purpose:
	// BotState lives in bot_engine_interface.hpp (the ABI boundary), so a field there would
	// force a full rebuild — a BotEngine member does not.
	struct MountRoll {
		bool wants = false;
		uint16_t mountId = 0; // Crystal mount ids exceed 255
		int64_t lastRollMs = 0;
	};
	std::unordered_map<uint32_t, MountRoll> botMountWants_;
public:
	BotEngine() = default;
	// The destructor is the ONE point every teardown passes through: BotEngineLoader::reload()
	// and ::unload() both funnel into destroyBotEngine() -> `delete engine`. Draining here means
	// no reload path — talkaction, bot_commands queue, debug,N, debug off — can leave a scheduled
	// .so lambda alive to fire after dlclose. Doing it in a specific deactivate function is what
	// failed before: the correct loop existed in deactivateAll(), which nothing ever called.
	~BotEngine() override {
		cancelPendingDispatcherEvents();
		// BOT_TEST_HARNESS: hand the unflushed audit tail to the main-binary sink while this
		// engine's code is still mapped (before dlclose wipes s_audBuf).
		botAudFlush();
	}

	// Public because bot_zgraph.cpp's anonymous-namespace flood-fill predicate needs it, and a
	// free function cannot reach a private member. Safe to expose: a pure static predicate over
	// item IDs with no state.
	// #341: what kind of door a closed/locked id is, and whether a bot at `level` gets through one
	// carrying action id `aid` (level 0 = no bot in context: no level gate). See bot_data.cpp.
	static BotDoorKind doorKind(uint16_t id);
	static bool doorAdmitsBot(BotDoorKind kind, uint16_t aid, uint32_t level);
	static const char* doorKindName(BotDoorKind kind);
	// Public for the same reason: bot_zgraph.cpp's door-bridge search is an anonymous-namespace
	// free function and needs the closedId -> openId table to recognise a door.
	static const std::unordered_map<uint16_t, uint16_t>& getDoorTable();


	// IBotEngine overrides
	void registerBot(const std::shared_ptr<Player>& player) override;
	void unregisterBot(uint32_t guid) override;
	bool activateBot(uint32_t guid) override;
	bool deactivateBot(uint32_t guid) override;
	void forceDeactivateBot(uint32_t guid) override;
	void forceDeactivateBotForReload(uint32_t guid) override;
	bool reactivateBotForReload(uint32_t guid) override;
	void deactivateAll() override;
	// Cancels every dispatcher event this engine owns. Called from ~BotEngine (the unconditional
	// teardown funnel) and from deactivateAll. See the definition for the rule new scheduling
	// call sites must follow.
	void cancelPendingDispatcherEvents();
	void pauseBotForDeath(uint32_t guid) override;
	void tick() override;
	uint32_t countActiveBots() const override;
	uint32_t countTotalBots() const override;
	BotState* getBotState(uint32_t guid) override;
	std::string getStatusText(uint32_t guid) override;
	void loadHuntData() override;
	std::string executeCommand(const std::string& botName, const std::string& command) override;

	void saveAllStates() override;
	void restoreAllStates() override;
	void clearPersistedStates() override;
	// #423: the Player rows (balance, player_items, ...) of the hibernation pool, at shutdown. The stock
	// shutdown save (SaveManager::saveAll) walks g_game().getPlayers(), and a hibernated bot is not in it.
	void saveHibernatedPlayersOnShutdown();
	// #423: the save of a bot Player that deactivateBot / forceDeactivateBot is about to release.
	void saveBotPlayerOnLeave(const BotState& bot, const std::shared_ptr<Player>& player, bool hibernated, const char* site);

	void setBotAIPaused(uint32_t guid, bool paused) override;
	void setAllBotsAIPaused(bool paused) override;

	// Hibernation
	bool hibernateBot(uint32_t guid) override;
	void notePinHibernateSkip(const BotState& bot, std::string_view path); // #276 [PIN] telemetry
	bool wakeBot(uint32_t guid) override;
	std::vector<uint32_t> getHibernatedBotGuids() const override;
	uint32_t getHibernatedBotGuidByName(const std::string &name) const override;
	std::shared_ptr<Player> getHibernatedBotPlayer(uint32_t guid) const override {
		auto it = hibernationPool_.find(guid);
		return (it != hibernationPool_.end()) ? it->second : nullptr;
	}
	void onPlayerSayNearBots(uint32_t playerId, const Position& pos, const std::string& text) override;
	void onPlayerPmToBot(uint32_t botGuid, uint32_t playerId, const std::string& text) override;
	// #69/#70 player <-> bot trade window (bot_trade.cpp). State is file-local to that TU.
	void loadTradePrices();
	void tickTrade(BotState& bot);              // 200 ms, every awake bot (aiPaused included)
	void tickTradeSweep(int64_t nowMs);          // tick top, self-throttled to 1 s
	bool tradeHoldsBot(uint32_t guid) const;     // an open trade freezes the bot's AI
	void endTradeForBot(BotState& bot, const char* why); // close + refund minted coins
	void beginTradeSession(BotState& bot, const std::shared_ptr<Player>& bp);
	void driveTradeSession(BotState& bot, const std::shared_ptr<Player>& bp);
	void makeTradeOffer(BotState& bot, const std::shared_ptr<Player>& bp, const std::shared_ptr<Player>& partner);
	void finishTradeSession(BotState& bot, const std::shared_ptr<Player>& bp, bool done, const char* why, const std::string& line);
	std::string tradeCommand(const std::string& args);
	// #71 chat negotiation: a line from the open-trade partner (local say, or a PM when pmBotGuid != 0).
	// true = consumed (the small-talk reply layer stays out of it).
	bool tradeHearPartner(uint32_t playerId, const std::string& text, uint32_t pmBotGuid);
	// #72/#450 wts/wtb router: an Advertising-channel line -> ONE PM quote from a sleeping bot.
	bool tradeRouterHear(uint32_t playerId, uint16_t channelId, const std::string& text);
	bool tradeHearPm(uint32_t botGuid, uint32_t playerId, const std::string& text);  // #71 talk, else router follow-up
	void tickTradeRouter(int64_t nowMs);  // queued router answers + hold expiry (every tick, via tickTradeSweep)
	std::shared_ptr<Player> tradeBotBody(const BotState& bot) const;  // awake Player or the hibernation-pool one
	// #450 "the bot comes to you" (bot_trade.cpp, [TRADE_DELIVERY]): a deal agreed by PM wakes a sleeping
	// bot off-screen near the player; it walks over, mints the goods / coins, opens the trade, leaves.
	int32_t tradeCatalogIntent(uint16_t itemId);  // -1 = not advertised; 0 both, 1 bots sell, 2 bots buy
	// #473: awakeOk = a deal already agreed (the yes / the hook): an awake idle bot walks over without the wake
	const char* tradeDeliveryRefuses(const BotState& b, uint32_t playerGuid, bool named, bool awakeOk = false);  // nullptr = may be sent
	// #473: a sleeping bot holding a router quote is refused the plain proximity wake (wakeBot, bot_engine.cpp)
	bool tradeQuoteHoldsWake(uint32_t guid);
	bool startTradeDelivery(BotState& bot, uint32_t playerId, uint8_t mode, uint16_t itemId, uint16_t count, int64_t unit, int32_t credit,
	                        const std::string& forced, std::string& why);
	void tickTradeDelivery(BotState& bot, const std::shared_ptr<Player>& bp);
	const char* tradeMintBundle(const std::shared_ptr<Player>& bp, bool coins, uint16_t itemId, uint16_t count, int64_t gp,
	                            std::shared_ptr<Item>& out, uint32_t& capBoost, std::string& freed);
	void tradeDropBundle(const std::shared_ptr<Player>& bp, const std::shared_ptr<Item>& bundle, bool coins, const char* why);
	void tradeCapRestore(const std::shared_ptr<Player>& bp, uint32_t boost);
	// #451 World Chat team-finding (bot_lfg.cpp): "lf ek, ed 300+" in a listed channel runs the
	// existing `party create ... near` flow for the speaker, then each recruit PMs the player.
	// Words/lines/limits in data/bot_chat/lfg_talk.json. true = an LFG line (the trade router stays out).
	void loadLfgTalk();
	bool lfgHear(uint32_t playerId, uint16_t channelId, const std::string& text);
	std::string lfgCommand(const std::string& args);
	void tickLfg(int64_t nowMs);  // queued recruit PMs (every tick; free when none are queued)
	uint32_t hibernateAllEligibleBots() override;
	uint32_t wakeAllHibernatedBots() override;
	uint32_t wakeBotsInRadius(const Position& pos, int radius) override;
	// #255: one-line `[WAKEPROX]` state + counters (awake/exempt counts, suppressed and allowed by source).
	std::string wakeProxReport(const WakeProxStats& s, const char* window) const;
	// #255: fold the 60s window into the since-off totals (called by the 60s log and on switch changes).
	void wakeProxRollWindow();
	// #261: the one place the switch changes state (command, re-arm, auto-expiry). `minutes` is the
	// off-lease window (ignored for on). A repeated `off` only re-arms the lease and strict flag.
	void setWakeProximity(bool on, bool strict, int32_t minutes, const char* why);
	// #261: once a tick; turns an expired `off` lease back on with a [WAKEPROX] warning.
	void tickWakeProxExpiry(int64_t nowMs);
	void tickKeepAwake(int64_t nowMs); // #109 scale test: `/cavebot keepawake`
	bool recoverOrphanForReload(uint32_t guid, const std::shared_ptr<Player>& player) override;

	// Liveness diagnostics (2026-06-09). buildProximityReport: per-anchor inventory of
	// bots in each density ring + wake outcomes in last 60s + state distribution.
	// buildPopulationReport: per-town bot count by state. broadcastAdminLog: log to
	// system journal + sendTextMessage to all isAccessPlayer() (GMs/GODs).
	std::string buildProximityReport();
	std::string buildPopulationReport() const;
	// BOT_NAV_REALISM Phase 1: distribution of active bots across the 30 tick-phase buckets.
	// Should be roughly uniform once guid-phasing is in effect (acceptance signal).
	std::string buildTickPhaseHistogram() const;
	void broadcastAdminLog(const std::string& multiline);
	std::vector<std::string> getActiveBotNames() const override;
	std::vector<std::string> getResidentNames() const override;
	std::vector<uint32_t> getActiveBotGuids() const override;
	uint32_t getOnlineBotTarget(uint32_t loaded) const override;
	size_t getHibernatedBotCount() const override;

private:
	// Materialize Player from DB and place in world (shared by activateBot reload-from-offline
	// and wakeBot). Returns shared_ptr<Player> on success, nullptr on failure.
	// `staged`: put the body on the staging tile, not where it was saved.
	std::shared_ptr<Player> materializePlayerFromDb(BotState &bot, bool staged = false);

	// v2 virtual simulator (BOT_HIBERNATION_V2.md): advances hibernated bots' state
	// machine + waypoint index in pure C++ memory (no engine ops).
	// Phase 6: index-based progression replaces the prior distance-interpolation model.
	// PERF_INVESTIGATION_2026-05-24 Phase A (2026-05-31): called every BotEngine::tick
	// with a wall-clock budget computed from load EWMA; rolling index across bots_ so
	// each hibernated bot is touched ~every 20s smeared across 200 ticks instead of
	// bursting once per 5s. budget_ms=0 means defer entirely this tick.
	size_t advanceWaypointIdx(uint32_t guid, size_t currentIdx, size_t totalSize, int64_t elapsed_ms);
	void virtualTick(int64_t budget_ms);
	void virtualAdvanceIdle(BotState &bot, int64_t elapsed_ms);
	void virtualAdvanceDwelling(BotState &bot, int64_t elapsed_ms);
	void virtualAdvanceTraveling(BotState &bot, int64_t elapsed_ms);
	// #284 (bot_engine.cpp). The ONLY writer of BotState::hibernated: BotPositionStore must know it.
	void setBotHibernated(BotState &bot, bool hibernated);
	void tickPositionFlush();
	void flushHibernatedPositions();
	std::string positionFlushReport(bool reset);
	std::string positionFlushCommand(const std::string &args);
	// Fresh per engine load: on = periodic flush runs (`/cavebot posflush off` = A/B arm).
	bool posFlushOn_ = true;
	int64_t posFlushNextMs_ = 0;
	uint32_t posFlushRuns_ = 0;      // flushes since the last [POS_FLUSH] line
	int64_t posFlushDispUs_ = 0;     // dispatcher time of those flushes (collect + queue)
	int64_t posFlushDispUsMax_ = 0;
	// Shared status for virtualTickCityRoute. NotActive = no route loaded;
	// StillWalking = advanced one index, currentPos updated; JustCompleted = route exhausted
	// this tick, cleared state, caller MUST do its own phase transition before returning.
	enum class VirtualRouteStatus { NotActive, StillWalking, JustCompleted };
	VirtualRouteStatus virtualTickCityRoute(BotState &bot, int64_t elapsed_ms);
	// Phase 2/3 — declared now for forward references; implemented later
	void virtualAdvanceHunting(BotState &bot, int64_t elapsed_ms);
	void virtualAdvancePartyHunt(BotState &bot, int64_t elapsed_ms);
	void virtualAdvanceAdvStone(BotState &bot, int64_t elapsed_ms);
	// Whole-trip Adventurer's Stone backstop, shared by the live trip (doAdventurerStone) and the
	// virtual twin. Armed at both trip starts; a trip with no entry (started before a restart's
	// restore, or by a path that predates this) is armed lazily on its first check, so the
	// backstop can never fire early. The budget is the longest configured dwell plus 5 s per
	// route waypoint plus 10 min of slack (~42 min at the defaults); nothing legitimate is longer.
	void armAdvStoneTripDeadline(uint32_t guid);
	bool advStoneTripOverdue(uint32_t guid);
	// The start town's temple (the forcefield's destination), for a trip that has to be ended
	// without stepping on the forcefield. Falls back to `fallback` when the town is unknown.
	Position advStoneHomeTemple(uint32_t startTownId, const Position& fallback) const;
	void endAdventurerStoneTripAtHome(BotState& bot, const std::shared_ptr<Player>& player, const char* reason);
	// #482: warmStart = a boot warm start's pick (bootWarmStart): a hunt in another town is entered
	// directly instead of being travelled to.
	bool virtualTryStartHunt(BotState &bot, bool warmStart = false);
	bool virtualTryStartPartyHunt(BotState &bot, int32_t forceScriptId = 0);
	void dissolveVirtualPartyHunt(uint32_t partyHuntId, const std::string& reason);
	void materializeCanaryParty(uint32_t partyHuntId);

public:
	// #434: an item the activation seeds or that a seeded, never-consumed supply produces (bot_supply.cpp
	// has the list). The save fingerprint (BotSaveFp) leaves it out: equipBot wipes and re-seeds the bag
	// at every activation (#426), so its count/charges/order changing is never a reason to save. Public:
	// the save fingerprint is a file-scope helper in bot_engine.cpp.
	static bool saveSeededItem(uint16_t itemId);

private:
	// AI state handlers (Phase 1)
	void processBot(BotState& bot);
	void doIdle(BotState& bot);
	void doDwelling(BotState& bot);

	// Journal line emitted whenever a bot reserves a NEW hunt script. Skipped on party
	// state restore (already logged at original assignment) and on DB restore at startup
	// (rehydrating saved state, not a new reservation). Format documented in cpp.
	void logHuntAssign(const BotState& bot, uint32_t scriptId, const char* tag = nullptr) const;

	// Combat handlers (Phase 3)
	void doSelfDefense(BotState& bot);
	// The "ignore" branch's single hit-back (#123): damage scaled to the level gap, never lethal.
	void ignoreHitBack(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& attacker);
	void doCombat(BotState& bot);
	void doFleeing(BotState& bot);
	void doPKAttack(BotState& bot);
	// finish: step after a target that runs away instead of keeping distance.
	void chaseTarget(BotState& bot, const std::shared_ptr<Creature>& target, bool finish = false);

	// Spectator cache (Gesior b_possible_targets pattern, 2026-05-27).
	// Refreshes bot.cachedPlayerIds + bot.cachedMonsterIds at most every 600ms (3 ticks).
	// Used for TARGET SELECTION sites; AOE damage paths bypass and call find() fresh.
	static constexpr int64_t SPECTATOR_CACHE_TTL_MS = 600;
	void refreshSpectatorCacheIfStale(BotState& bot);
	void castSpell(BotState& bot, const std::shared_ptr<Creature>& target);
	// #358 spell coverage
	double spellExpectedDamage(const std::shared_ptr<Player>& player, const ResolvedSpell& spell);
	// focus / crippling / pull / party (`* mas sio`) spells, support group, before the attack (bot_combat.cpp)
	bool tryCombatBuff(BotState& bot, const std::shared_ptr<Creature>& target);
	// ---- #197 monk (bot_monk.cpp) ----
	// The monk rotation: harmony build-and-spend as a rule ladder (the damage maximiser cannot
	// express "build to 5, then spend"), area/chain counting, the monk ultimate through
	// ultAoeAllowed, and the PvP kill window. castSpell hands base vocation 9 here after its PZ /
	// 2 s interval / z-grace / sight gates. singleTargetOnly = gang / fishing-defence latch.
	// Returns true when an attack (or a focus spell) went out.
	bool castMonkSpell(BotState& bot, const std::shared_ptr<Creature>& target, bool singleTargetOnly);
	// Heal-slot upkeep for monks (no-op otherwise): [BOT_SERENE] telemetry, the virtue
	// maintainer, the gang squad heal and the periodic [MONK_STATS] line.
	void maybeMonkUpkeep(BotState& bot);
	// Casts `want` when it differs from the current virtue. urgent skips the 60 s pacing (PvP).
	bool monkEnsureVirtue(BotState& bot, Virtue_t want, const char* why, bool urgent);
	// Solo emergency (<= 30 % HP, harmony >= 3, never in PvP): exura mas nia before the ladder.
	bool monkEmergencyHeal(BotState& bot, int32_t hpPct, bool pvp);
	// exura tio sio on another player. True when cast.
	bool monkHealOther(BotState& bot, const std::shared_ptr<Player>& who, const char* why);
	// Server-faithful chain simulation (Combat::pickChainTargets: nearest valid creature within
	// `hop` sqm of the previous link, starting at the caster). Counts monsters (and enemy players
	// when pvp); outUnsafe = a player the server WOULD damage, who is not a hostile, would be picked.
	int32_t monkChainCount(BotState& bot, int32_t hop, int32_t maxTargets, uint32_t targetId, bool pvp,
		bool& outUnsafe, int32_t* outPlayers = nullptr);
	const ResolvedSpell* selectAttackSpell(BotState& bot, const std::shared_ptr<Creature>& target,
		double* outBestScore = nullptr);
	void doHealing(BotState& bot);

	// AoE spell system
	// Dynamic spell tables (built at init from server registry + Lua files)
	void buildSpellTables();
	std::vector<ResolvedSpell> resolvedSingleSpells_[BOT_VOC_SLOTS]; // index by baseVoc (kBotBaseVocs)
	std::vector<ResolvedSpell> resolvedAoeSpells_[BOT_VOC_SLOTS];
	std::vector<ResolvedRune> resolvedAoeRunes_;
	ResolvedRune resolvedSdRune_;
	static bool isInAoeArea(const Position& botPos, const Position& targetPos,
		AoeAreaType areaType, Direction dir, int32_t areaSize, int32_t innerSize = 0);
	// Matrix-driven hit predicate using parsed Lua arrays. Picks cardinal vs diagonal matrix
	// based on dir. For needDirection=true, the {3}/{2} anchor maps to caster+1 forward; for
	// non-directional self-area, it maps to the caster. Falls back to false if no matrix.
	static bool isInAreaMatrix(const Position& casterPos, const Position& targetPos,
		const AreaMatrix* cardinal, const AreaMatrix* diagonal,
		Direction dir, bool needDirection);
	// Helper that prefers matrix lookup when bound on the spell, else falls back to
	// the legacy enum predicate. Use this in place of raw isInAoeArea at call sites
	// that have a ResolvedSpell* in scope.
	static bool spellHits(const Position& casterPos, const Position& targetPos,
		const ResolvedSpell& spell, Direction dir);
	static bool runeHits(const Position& casterPos, const Position& targetPos,
		const ResolvedRune& rune, Direction dir);
	Direction findBestWaveDirection(BotState& bot, const ResolvedSpell* spell,
		const std::vector<std::shared_ptr<Creature>>& nearby, int32_t& outCount,
		double* outWeightedCount = nullptr);
	int32_t countAoeTargets(BotState& bot, const ResolvedSpell* spell, Direction dir,
		std::vector<std::shared_ptr<Creature>>& outTargets, double* outWeightedCount = nullptr);
	const ResolvedSpell* selectAoeSpell(BotState& bot, Direction& outBestDir,
		int32_t* outBestCount = nullptr, double* outBestScore = nullptr,
		const std::shared_ptr<Creature>& pvpTarget = nullptr);
	// Returns false when nothing was cast (no target, mana budget, or a protected bystander in the area).
	bool castAoeSpell(BotState& bot, const ResolvedSpell* spell, Direction bestDir, uint32_t spareId = 0);
	// Ultimate-AoE gate (bot_combat.cpp). pvp context = the target or the bot's attacker/attacked
	// creature is a player, PK_ATTACK, or a PvP hit in the last 10 s. Allowed: pvp, or monsters >=
	// botUltAoeMinMonsters. A refusal logs a rate-limited [ULT_AOE] skip when logSkip.
	bool ultAoePvpContext(BotState& bot, const std::shared_ptr<Creature>& target);
	bool ultAoeAllowed(BotState& bot, const ResolvedSpell& spell, int32_t monsters, bool pvp,
		const char* site, bool logSkip);
	// PvP AoE (combat round 2026-11-23): an ENEMY player is a legitimate area-spell target. Enemy =
	// hostile to this bot or its party: the bot's own player target (targetId; not in a human-led
	// party, which is defence only, see humanPartyPvpBlocked), a player attacking the bot, its
	// attackerId, or a player attacking the bot's party leader/partner. Never a partner, guild mate
	// or gang mate, never in a PZ, never a GM/ghost. aoeClipsBystander skips enemies, so the bystander guard still protects
	// everyone else.
	bool isAoeEnemyPlayer(BotState& bot, const std::shared_ptr<Player>& self,
		const std::shared_ptr<Player>& p, uint32_t targetId) const;
	// Enemy players on the bot's floor within 8x6 tiles (candidates; spellHits/LOS per spell).
	std::vector<std::shared_ptr<Player>> collectAoeEnemyPlayers(BotState& bot, uint32_t targetId) const;
	// How many of `enemies` this spell hits from `me` in `dir` (area matrix + LOS).
	static int32_t countAoeEnemyHits(const Position& me, const ResolvedSpell& spell, Direction dir,
		const std::vector<std::shared_ptr<Player>>& enemies);
	// #91 follow-up: a bot in a party led by a REAL player never starts PvP. It may hit a player only in
	// defence: one that is attacking it, its leader or a partner. true = blocked ([PVP_SKIP] logged).
	bool humanPartyPvpBlocked(BotState& bot, const std::shared_ptr<Creature>& target, const char* site);
	// #79 guild sides. PvP sites (gang victim/recruit, random PK, vigilante, self-defence): true =
	// refused because `other` is an ally. Party sites (invite, roster): true = refused because `other`
	// is an enemy. Both log a rate-limited [GUILD_SIDE] line for any non-neutral relation.
	bool guildPvpRefused(const BotState& bot, const std::shared_ptr<Player>& other, const char* site);
	bool guildPartyRefused(const BotState& bot, uint32_t otherGuid, const std::shared_ptr<Player>& other, const char* site);
	// #78 bot guilds (bot_guild.cpp). loadGuildCsv + startGuildReconcile run from loadHuntData;
	// tickGuilds polls the executable-side store; applyBotGuild sets the Guild/rank on a bot's Player
	// (registerBot calls it too, so a bot that registers after the reconcile gets it at once).
	void loadGuildCsv();
	void startGuildReconcile();
	void tickGuilds(int64_t nowMs);
	void applyBotGuild(const std::shared_ptr<Player>& player);
	// #435: every 60 s, reconcile every bot Player (awake and pooled) with its Guild's online list and
	// drop listed bot Players that are no longer in the game; logs `[GUILD_ONLINE] 60s` (drift=0 expected).
	void auditGuildOnline(int64_t nowMs);
	std::string guildCommand(const std::string& args);
	// RETRY_WAIT: a write hit a deadlock/lock timeout and was rolled back; READING again at guildRetryAtMs_.
	// DONE also follows a write that failed for good (the unchanged tables are applied); guildFailReason_
	// then says why and /cavebot guilds shows status=failed (<reason>).
	enum class GuildPhase : uint8_t { OFF, READING, WRITING, RETRY_WAIT, APPLYING, DONE, FAILED };
	GuildPhase guildPhase_ = GuildPhase::OFF;
	uint64_t guildTicket_ = 0;
	int64_t guildNextPollMs_ = 0;
	int64_t guildStartMs_ = 0;
	int64_t guildJobStartMs_ = 0; // the current store job (the timeout is per job, not per reconcile)
	int64_t guildRetryAtMs_ = 0;
	uint32_t guildAttempt_ = 0; // write attempts of this reconcile
	std::string guildFailReason_; // "" = no failure
	std::vector<botguild::Spec> guildSpecs_;
	std::string guildStatus_ = "off";
	botguild::Snapshot guildSnap_; // the snapshot the Players are set from
	std::unordered_map<uint32_t, uint32_t> guildRankOfBot_; // bot guid -> rank id (from guildSnap_)
	std::vector<uint32_t> guildApplyQueue_; // bot guids still to set in memory (a few per tick)
	uint32_t guildApplied_ = 0;
	uint32_t guildPlanCreated_ = 0; // of the plan that was written (for the [GUILD] reconcile line)
	uint32_t guildPlanChanged_ = 0;

	// #80 guild assist (bot_guild_assist.cpp). A guild bot that takes up a fight with a non-ally player
	// (doSelfDefense, fight or flee; never the outlevel-ignore branch) opens a CALL: a few awake allies
	// nearby walk over at once, and a few hibernated allies are woken one at a time through the ordinary
	// proximity wake (the in-view guard stages them off-screen, so they walk in). An ally engages only an
	// attacker that carries a skull (a justified attack: no skull for the ally) and that passes the #123
	// gang limits. #452: each eligible ally also rolls botGuildAssistAllyChancePct to answer. After the fight
	// a hunter goes back to its hunt; every other ally (awake or woken) waits out its PZ lock / white skull
	// and REROLLS its next activity the way a party-hunt member does after a disband (sendExPartyMemberHome);
	// nobody logs out (the off-screen logout and botGuildAssistLogoutSpacingMs are gone).
	// Runtime switch `/cavebot guilds assist on|off` (starts from botGuildAssistEnable at every engine load);
	// test hook `/cavebot guilds assisttest <victim>;<attacker>[;<ally>...]`. Telemetry [GUILD_ASSIST].
	// #452: PLAYER guilds too (#81): a bot of a player guild that is attacked calls that guild's bots, and a
	// REAL member hit by a player (scanPlayerGuildAssist, damage map, every 500 ms) calls them as well. Same
	// gates; sub-switch `/cavebot guilds assist players on|off` (runtime, on at every engine load).
	enum class AssistPhase : uint8_t { APPROACH, FIGHT, COOLDOWN };
	struct GuildAssistAlly {
		uint32_t callId = 0;
		uint32_t guildId = 0;     // the ally's own guild (bot guild or player guild)
		bool woken = false;       // the call woke it (it logs out again); false = it was awake already
		AssistPhase phase = AssistPhase::APPROACH;
		Position origin;          // where it stood when it joined (woken: its wake landing, off-screen)
		int64_t joinedMs = 0;
		int64_t phaseSinceMs = 0;
		int32_t joinDist = 0;
		bool holdLogged = false;
		bool arrived = false;       // logged its first "in range" moment
		int64_t nextHoldLogMs = 0;  // [GUILD_ASSIST] hibernate held: one line per ally per 30 s
		uint32_t hibHolds = 0;      // hibernate/logout requests held while it assists
	};
	struct GuildAssistCall {
		uint32_t id = 0;
		uint32_t guildId = 0;
		uint32_t victimGuid = 0;
		std::string victimName;
		bool victimReal = false;  // #452: a real member of a player guild (not a bot)
		uint32_t attackerId = 0;  // creature id
		std::string attackerName;
		bool attackerIsBot = false;
		int32_t attackerLevel = 0;
		Position at;              // where the call was opened (the victim)
		int64_t openedMs = 0;
		int64_t expiresMs = 0;
		int64_t nextWakeMs = 0;
		bool forced = false;      // assisttest
		bool closed = false;
		const char* endReason = "";
		uint32_t joined = 0, woken = 0, engaged = 0, wakeTries = 0;
		uint32_t reserveUsed = 0; // wakes the density reserve let past the cap (<= botGuildAssistMaxWakes)
		std::vector<uint32_t> wakeQueue; // hibernated allies still to wake, best first
		std::unordered_set<uint32_t> namedWake; // assisttest-named: allowed through `wakeproximity off`
		std::unordered_map<uint32_t, uint8_t> wakeAttempts; // per queued ally (held/refused wakes are retried)
	};
	struct GuildAssistStats {
		uint32_t opened = 0, skipped = 0, joins = 0, wakesOk = 0, wakesHeld = 0, wakesRefused = 0;
		uint32_t engages = 0, holds = 0, rerolls = 0, releases = 0, drops = 0;
		uint32_t reserveUsed = 0, hibHeld = 0;
		uint32_t realVictims = 0;   // #452: calls opened for a real member of a player guild
		uint32_t allyRollSkips = 0; // #452: eligible allies whose own roll said no
		bool any() const {
			return opened + skipped + joins + wakesOk + wakesHeld + wakesRefused + engages + holds + rerolls + releases + drops
				+ reserveUsed + hibHeld + realVictims + allyRollSkips > 0;
		}
	};
	// #452: who was attacked. bot = nullptr for a real member of a player guild.
	struct AssistVictim {
		BotState* bot = nullptr;
		std::shared_ptr<Player> player;
		uint32_t guid = 0;
		std::string name;
		uint32_t guildId = 0; // its bot guild (#78) or player guild (#81)
	};
	void guildAssistOnAttacked(BotState& victim, const std::shared_ptr<Player>& self, const std::shared_ptr<Creature>& attacker);
	// #452: real members of player guilds with bots, hit by a player in the last 2 s (self-throttled 500 ms).
	void scanPlayerGuildAssist(int64_t nowMs);
	// One `[GUILD_ASSIST] skip` line per (victim, reason) per 30 s.
	void guildAssistLogSkip(uint32_t victimGuid, const std::string& victimName, const std::string& attackerName,
		const std::string& why, const std::string& detail);
	// Opens a call (organic or assisttest). Returns the call id, or 0 with `why` set.
	uint32_t openGuildAssistCall(const AssistVictim& victim, const std::shared_ptr<Player>& attacker, bool forced,
		const std::vector<BotState*>& named, std::string& why, std::string& detail);
	void tickGuildAssist(int64_t nowMs);
	bool tickGuildAssistAlly(BotState& bot, const std::shared_ptr<Player>& player);
	void joinGuildAssist(GuildAssistCall& call, BotState& ally, bool woken);
	void guildAssistRelease(BotState& bot, GuildAssistAlly& a, const char* reason); // leaves the bot as it is
	// #452: the assist is over for this ally -> the party-disband reroll (sendExPartyMemberHome), no logout
	void guildAssistReroll(BotState& bot, GuildAssistAlly& a, const char* reason);
	void guildAssistEndCall(GuildAssistCall& call, const char* reason, int64_t nowMs);
	std::string guildAssistCommand(const std::string& args);
	std::string guildAssistTest(const std::string& args);
	// #80 round 13: true = `guid` is a guild-assist ally, so no hibernate/logout path but the assist's
	// own (path guild_assist) and an operator's by name (admin) may take it out of the world. Bounded by
	// the ally's phase caps (approach TTL+30 s, fight 10 min, PZ wait 15 min, leave 3 min), after which it
	// is released and the hold ends. Logs `[GUILD_ASSIST] hibernate held` (one line per ally per 30 s).
	bool assistHoldsBot(uint32_t guid, std::string_view path);
	bool assistOn_ = false;
	bool assistPlayersOn_ = true; // #452 sub-switch: player guilds take part (bot victims and real victims)
	int64_t assistNextPlayerScanMs_ = 0;
	std::unordered_map<uint64_t, int64_t> assistPlayerSeenMs_; // #452 (real victim guid, attacker id) -> last check
	uint32_t assistSeq_ = 1;
	int64_t assistNextTickMs_ = 0;
	int64_t assistNextSummaryMs_ = 0;
	std::map<uint32_t, GuildAssistCall> assistCalls_;
	std::unordered_map<uint32_t, GuildAssistAlly> assistAllies_;   // ally guid -> its part in a call
	std::unordered_map<uint32_t, int64_t> assistGuildCooldownUntil_; // guild id -> no new organic call before
	std::unordered_map<uint64_t, int64_t> assistSkipLogMs_;          // (victim, reason) -> last skip line
	GuildAssistStats assist60s_;
	GuildAssistStats assistTotal_;

	// #81 player guilds opting in to bot members (bot_guild_player.cpp). Polls guild_invites /
	// guild_membership on the bot-DB worker (BotGuildStore::requestPlayers), decides invites by the
	// botGuildPlayers* rules, writes only the bot's own rows, mirrors the result on the Players, and
	// speaks in the guild channel (data/bot_chat/guild_talk.json). Runtime switch `/cavebot guilds players
	// on|off` (starts from botGuildPlayersEnable at every engine load). Telemetry [GUILD_PLAYER].
	enum class GpOpKind : uint8_t { INVITE, ACCEPT, DECLINE, LEAVE };
	struct GpOp {
		GpOpKind kind = GpOpKind::ACCEPT;
		uint32_t botGuid = 0;
		uint32_t guildId = 0;
		uint32_t rankId = 0;   // ACCEPT: the rank row of level 1
		uint32_t speakerId = 0; // creature id of the player who asked in game (0 = website / admin)
		std::string reason;    // DECLINE: why; LEAVE: kicked_ingame | admin
		std::string guildName; // INVITE from the `playerinvite` test hook: the guild by name (guildId 0)
	};
	struct GpChatGuild {
		int64_t nextAmbientMs = 0;
		int64_t lastLineMs = 0;
		std::deque<int64_t> hour;          // line times of the last hour (cap)
		std::unordered_set<uint32_t> seen; // real players seen in the channel (greet on a new one)
		bool seeded = false;
		std::deque<std::string> recent;    // last lines (no repeat)
		uint32_t lastBot = 0;
	};
	struct GpPendingLine {
		int64_t dueMs = 0;
		uint32_t guildId = 0;
		uint32_t botGuid = 0;
		std::string text;
		std::string kind;
	};
	struct GpStats {
		uint32_t polls = 0, invites = 0, accepted = 0, declined = 0, waited = 0, left = 0, removed = 0, failed = 0;
		uint32_t lines = 0, replies = 0, heard = 0, skipped = 0;
	};
	void loadGuildPlayers();
	void tickGuildPlayers(int64_t nowMs);
	void startGuildPlayerJob(int64_t nowMs);
	void handleGuildPlayerResult(BotGuildStore::PlayersResult& res, int64_t nowMs);
	void adoptGuildPlayerSnapshot(const botguild::PlayerSnapshot& snap, int64_t nowMs);
	void decideGuildPlayerInvites(int64_t nowMs);
	bool applyPlayerGuild(const std::shared_ptr<Player>& player, uint32_t guildId, uint32_t rankId);
	void tickGuildPlayerChat(int64_t nowMs);
	// queue a line from `botGuid` into `guildId`'s channel (kind = join|bye|ambient|greet|reply:<id>|name)
	bool queueGuildPlayerLine(uint32_t guildId, uint32_t botGuid, const std::string& kind, const std::string& player,
		int64_t delayMs, bool force);
	size_t sayGuildPlayerLine(uint32_t guildId, uint32_t botGuid, const std::string& text); // -> listeners
	// `guilds hear <playerCreatureId> <text>` (game.cpp guild-channel hook) and the `playerhear` test hook
	std::string onGuildChannelSay(uint32_t playerId, const std::string& text, bool force);
	bool guildPlayerBusy(uint32_t botGuid) const; // an op of this bot is queued or in flight
	// PM verbs `ginvite` / `gkick` (bot_verb.cpp); returns the reply, sets result
	std::string guildPlayerVerb(BotState& b, const std::shared_ptr<Player>& bp, const std::shared_ptr<Player>& speaker,
		const std::string& verb, std::string& result);
	std::string guildPlayersCommand(const std::string& sub, const std::string& args);
	bool gpOn_ = false;
	enum class GpPhase : uint8_t { IDLE, READING, WRITING };
	GpPhase gpPhase_ = GpPhase::IDLE;
	uint64_t gpTicket_ = 0;
	int64_t gpNextPollMs_ = 0;
	int64_t gpJobStartMs_ = 0;
	int64_t gpNextResultPollMs_ = 0;
	bool gpPollNow_ = false;
	std::vector<GpOp> gpQueue_;    // ops for the next job
	std::vector<GpOp> gpInFlight_; // ops of the job in flight (same order as its results)
	botguild::PlayerSnapshot gpSnap_;
	bool gpHaveSnap_ = false;
	std::unordered_map<uint32_t, botguild::PlayerGuildInfo> gpGuilds_; // player guild id -> info (last snapshot)
	std::unordered_map<uint32_t, uint32_t> gpRankOfBot_;               // bot guid -> rank id in its player guild
	std::unordered_map<uint64_t, int64_t> gpDeclinedUntil_;            // (bot << 32 | guild) -> re-invite declined until
	std::unordered_map<uint32_t, int64_t> gpJoinCooldownUntil_;        // guild -> next accept allowed
	std::unordered_map<uint64_t, uint32_t> gpInviter_;                 // (bot << 32 | guild) -> speaker creature id
	std::unordered_map<uint64_t, std::string> gpWaitLogged_;           // (bot << 32 | guild) -> last wait reason logged
	std::unordered_map<uint32_t, std::string> gpLeaveReason_;          // bot guid -> reason of its own leave in flight
	std::unordered_map<uint32_t, GpChatGuild> gpChat_;
	std::vector<GpPendingLine> gpPending_;
	int64_t gpNextChatScanMs_ = 0;
	int64_t gpNextSummaryMs_ = 0;
	std::string gpStatus_ = "off";
	GpStats gp60s_;
	GpStats gpTotal_;
	// true when the bot is in (or walking in to) a party led by a real player. Works hibernated too.
	bool inHumanLedParty(const BotState& bot) const;
	// #91 follow-up, corrected 2026-11-23: would this AoE (spell+dir, or a rune at runeCenter) hit a
	// player the server WOULD damage (aoeWouldDamage) who is not a hostile (isAoeEnemyPlayer, spareId
	// as the target)? Mirrors the server: same-party players and, with the caster's secure mode on,
	// unmarked players are spared by it, so they do not refuse. anyPlayer only feeds the log.
	std::string aoeClipsBystander(BotState& bot, const ResolvedSpell* spell, Direction dir,
		const Position* runeCenter, uint32_t spareId, bool anyPlayer, const char* site);
	// Would the server's area combat damage p if self cast now? Combat::canDoCombat (protection level,
	// PZ / no-PvP tile, GM, Lua onTargetCombat party + secure-mode rules) + the Expert-PvP area decision.
	static bool aoeWouldDamage(const std::shared_ptr<Player>& self, const std::shared_ptr<Player>& p);
	// PvP splash: is p an uninvolved player the server would damage (aoeWouldDamage and not
	// isAoeEnemyPlayer)? Exactly the AoE rule: the target itself is not exempt.
	bool isPvpBystander(BotState& bot, const std::shared_ptr<Player>& self, const std::shared_ptr<Player>& p,
		const std::shared_ptr<Creature>& target) const;
	// PvP splash: name of a bystander this chain spell could reach ("" = none). A reachability search
	// over everything Combat::pickChainTargets accepts as a link, so a superset of what it picks.
	std::string chainReachesBystander(BotState& bot, const ResolvedSpell& spell,
		const std::shared_ptr<Creature>& target, const char* site);
	std::shared_ptr<Item> pvpSafeAmmo(const std::shared_ptr<Player>& self, const std::shared_ptr<Item>& ammo,
		const std::shared_ptr<Creature>& target) override;
	void onBotPvpHit(const std::shared_ptr<Player>& self, const std::shared_ptr<Player>& target, int32_t points) override;
	bool areRaidMates(uint32_t guidA, uint32_t guidB) const override;
	bool areBossRaidMates(uint32_t guidA, uint32_t guidB) const override;
	void flushBotPvpHits(int64_t now);
	bool isAssistFighting(uint32_t guid) const {
		const auto it = assistAllies_.find(guid);
		return it != assistAllies_.end() && it->second.phase == AssistPhase::FIGHT;
	}
	struct PvpHitTally {
		std::string bot, target;
		const char* site = "";
		int64_t damage = 0;
		uint32_t hits = 0;
		int64_t sinceMs = 0;
	};
	std::unordered_map<uint64_t, PvpHitTally> pvpHits_; // (bot guid, target guid) -> damage not logged yet
	std::shared_ptr<Item> pvpPlainArrow_; // pvpSafeAmmo: never in a container, shared by every bot
	std::shared_ptr<Item> pveSingleArrow_; // the same for a shot at a monster
	// Party members (and leader) inside this spell's area that the server spares ([AOE_PARTY]).
	static int32_t countAoeSparedPartners(const std::shared_ptr<Player>& self, const ResolvedSpell& spell, Direction dir);
	// One [AOE_FALLBACK] line per bot per 5 s: an AoE refused (bystander / pre-cast) and what ran instead.
	void logAoeFallback(BotState& bot, const std::string& aoe, const std::string& to, bool pvp, const char* site);

	// Rune system — uses real server RuneSpell::executeUse() path
	std::shared_ptr<Item> findRuneInBackpack(const std::shared_ptr<Player>& player, uint16_t runeItemId);
	std::tuple<Position, int32_t, double> findBestRunePosition(BotState& bot, CombatType_t combatType);
	bool executeRune(BotState& bot, const std::shared_ptr<Item>& runeItem,
		const Position& targetPos, const std::shared_ptr<Creature>& targetCreature);

	// Unified damage estimation
	double estimateDamage(int32_t level, int32_t mlevel, double avgMlevelCoef, double avgConstant);

	void exitCombat(BotState& bot);
	void exitPK(BotState& bot);
	void checkVigilante(BotState& bot);
	bool startVigilante(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Player>& pker);
	void checkRandomPK(BotState& bot);

	// Hunting handlers (Phase 4)
	void doHunting(BotState& bot);
	bool tryStartHunt(BotState& bot);
	bool tryStartCityWalk(BotState& bot);
	// preChosenPatrolIdx: PATROLLING entry index chosen by the caller. Defaulted, so every
	// existing call site keeps today's behaviour (a fresh botPatrolEntryIdx roll). The four
	// teleport sites in doHuntTravel pass the index they actually placed the bot on —
	// without that the bot lands on one waypoint and is told to walk to another.
	void beginHuntPhase(BotState& bot, HuntPhase phase, size_t preChosenPatrolIdx = kNoPatrolIdx);
	// #318: TRAVEL_TO starts at the nearest walkable leading NODE/STAND row, not wp 1 (live only).
	void resumeTravelToAtNearest(BotState& bot, const HuntScript& script);
	void doHuntPrepare(BotState& bot);
	void doHuntTravel(BotState& bot);
	void doHuntLeaving(BotState& bot);
	void doHuntPatrol(BotState& bot);
	void doHuntResupply(BotState& bot);
	bool advanceHuntWaypoint(BotState& bot);
	bool navigateToHuntWaypoint(BotState& bot);
	void scanAndAttackMonster(BotState& bot);
	bool hasNearbyReachableTargets(BotState& bot);
	// Everything the target scan asks of a monster, except that it can be walked to.
	bool isHuntPrey(BotState& bot, const std::shared_ptr<Player>& player, const HuntScript& script,
		const std::shared_ptr<Creature>& creature, const char* kind);

	// --- RESIDENTS of the starter islands (bot_resident.cpp) ----------------
	struct Resident {
		botresident::Island island = botresident::Island::Rookgaard;
		int32_t rank = 0; // 1-20; 0 = its row is not usable, it never logs in
		botresident::Cell place; // its reserved place: where it stands or walks to
		std::vector<botresident::Cell> path; // the rest of the walk; empty = it stands
		size_t step = 0;
		int64_t stayUntilMs = 0;
		int64_t nextTurnMs = 0;
		int64_t greetAtMs = 0; // 0 = nothing to say
		int64_t byeAtMs = 0;
		int64_t nextOfferMs = 0; // no wake before this
		int64_t nextLookMs = 0;
		int64_t blockedSinceMs = 0;
		int64_t hurtMs = 0;
		int64_t nextEscapeMs = 0;
		int32_t lastHealth = 0;
		int32_t strolls = 0; // street spots left of a stroll
		bool offSet = false; // reported as standing outside its area
		botresident::Cell fightAt; // where a player attacked it
		int64_t nextFoeMs = 0;
		int64_t foeGoneMs = 0; // since when the attacker is out of sight
	};
	enum class ResidentAim : uint8_t {
		Any,
		Street, // a street spot when there is a free one
		Safe, // protection zone only
		Temple, // a temple spot when there is a free one
	};
	struct ResidentStats { // of the running minute
		uint32_t moves = 0, greets = 0, wakes = 0, held = 0, guests = 0, placed = 0, offSet = 0, escapes = 0, deaths = 0;
		uint32_t fights = 0, flees = 0, ignores = 0;
		uint64_t awakeUs = 0, asleepUs = 0, passUs = 0;
	};
	bool isResident(uint32_t guid) const {
		return residents_.contains(guid);
	}
	void rememberResident(BotState& bot, const std::shared_ptr<Player>& player);
	void forgetResident(uint32_t guid);
	std::string loadResidentData(); // spots and equipment; needs the live map
	botresident::TileFacts residentTileFacts(const botresident::Cell& c) const; // bot_zgraph.cpp
	bool activateResident(BotState& bot);
	bool wakeResident(BotState& bot, bool asked);
	void tickResidents(int64_t now); // once per tick: population, guests, log line
	void tickResident(BotState& bot); // an awake one
	void virtualTickResident(BotState& bot, int64_t now); // an asleep one
	bool refusesResidentCommand(const std::string& botName, const std::string& command) const;
	std::string residentCommand(const std::string& args);

	// Reserves a free place. `area` < 0 = anywhere on the island. False = nothing fits.
	bool takeResidentPlace(BotState& bot, Resident& r, int32_t area, ResidentAim aim, const std::function<bool(const botresident::Cell&)>& fits);
	bool walkResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player);
	bool sendResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, ResidentAim aim, const std::function<bool(const botresident::Cell&)>& fits);
	void arriveResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, int64_t now);
	void stepResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, int64_t now);
	void stayResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, int64_t now);
	void returnResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player);
	void guardResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, int64_t now);
	// Attacked by a player: the decision, the fight and the flee of every other bot (bot_combat.cpp), but its own steps.
	bool residentFight(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, int64_t now);
	void endResidentFight(BotState& bot);
	void residentFightMove(BotState& bot, const std::shared_ptr<Creature>& target);
	void residentFlee(BotState& bot, const std::shared_ptr<Creature>& attacker);
	static bool isFighting(const BotState& bot) {
		return bot.state == BotAIState::COMBAT || bot.state == BotAIState::FLEEING;
	}
	// No bot starts a fight with a player on a starter island. Asked at every place where one could.
	bool starterIslandPeace(const BotState& bot, const Position& target, const char* site);
	void residentDeathStep(BotState& bot, Resident& r, int64_t now);
	void sayByeResident(BotState& bot, const std::shared_ptr<Player>& player);
	bool bodyForResident(BotState& bot, Resident& r);
	void logoutResident(BotState& bot, Resident& r);
	bool residentStepOpen(const std::shared_ptr<Player>& player, const botresident::Cell& to) const;
	bool residentSeen(const botresident::Cell& c) const;
	std::vector<botresident::Cell> hiddenWay(const botresident::Cell& place) const;
	bool planEntrance(Resident& r) const;
	bool fetchResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player, const std::function<bool(const botresident::Cell&)>& fits);
	void enterResident(BotState& bot, Resident& r, const std::shared_ptr<Player>& player);
	void faceResident(BotState& bot, const Resident& r, const std::shared_ptr<Player>& player);
	bool residentCapReached(const botresident::Cell& c, uint32_t exceptGuid) const;
	bool tickResidentPopulation();
	void tickResidentGuests(int64_t now);
	void equipResident(BotState& bot, const Resident& r, const std::shared_ptr<Player>& player);
	std::string residentReport() const;
	uint32_t residentAccountId_ = 0; // 0 = none
	bool residentPlacesReady_ = false;
	std::unordered_map<uint32_t, Resident> residents_; // by guid
	botresident::CheckedSet residentSet_;
	botresident::SpotBook residentSpots_;
	std::unordered_map<uint64_t, int64_t> residentClosed_; // tile -> until when they walk around it
	std::array<int64_t, botresident::ISLANDS> residentGuestMs_ {};
	int64_t residentPassMs_ = 0;
	int64_t residentPopulationMs_ = 0;
	int64_t residentSummaryMs_ = 0;
	ResidentStats residentStats_;
	struct ResidentKit {
		botresident::Island island = botresident::Island::Rookgaard;
		int32_t vocation = 0, levelMin = 0, levelMax = 0;
		std::vector<std::pair<Slots_t, uint16_t>> worn;
		uint16_t ammo = 0; // into the quiver
		std::vector<std::pair<uint16_t, uint16_t>> bag; // item, count
	};
	std::vector<ResidentKit> residentKits_;

	// Says a greeting to the NPC the bot has walked up to, facing it. Shared by the town visit and the residents.
	void greetVisitedNpc(BotState& bot, const std::shared_ptr<Player>& player, const std::string& npcName);

	// --- EFFICIENCY (bot_efficiency.cpp) ------------------------------------
public:
	// Asked right before a bot attacks, heals, drinks, shields or taunts. False: it lets this turn pass.
	bool mayAct(BotState& bot, botefficiency::Kind kind, const std::shared_ptr<Creature>& foe = nullptr);
	static bool turnLost(const BotState& bot, botefficiency::Kind kind); // only looks
	int32_t raidEfficiencyOf(uint32_t guid) const; // 0 = not in a raid (bot_boss.cpp)
	int32_t eventEfficiencyOf(uint32_t guid) const; // 0 = not at an event (bot_event.cpp)
	static bool eventBelowFull();

private:
	enum class EfficiencyNote : uint8_t { DEATH, STUCK, STALE };
	static std::string eventEfficiencyText();
	static uint64_t raidTurnsLost();
	static uint64_t eventTurnsLost();
	void efficiencySample(const BotState& bot);
	void efficiencyNote(const BotState& bot, EfficiencyNote what);
	void efficiencyJournal();
	std::string efficiencyCommand(const std::string& arg);
	static std::string efficiencyBotCommand(const BotState& bot, const std::string& arg);

	// --- RUNAWAY (bot_runaway.cpp) -----------------------------------------
	// A single-target attack reaches `target` now or as soon as the shared cooldown ends.
	bool canHitNow(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& target);
	std::shared_ptr<Creature> preyInReach(BotState& bot, const std::shared_ptr<Player>& player, uint32_t exceptId);
	// Once a tick with a target: returns the target to fight (another one after a switch).
	std::shared_ptr<Creature> runawayTick(BotState& bot, const std::shared_ptr<Player>& player,
		const std::shared_ptr<Creature>& target, bool& finish);
	void noteRunawayKill(BotState& bot);
	void tickFightMeter(BotState& bot, const std::shared_ptr<Player>& player);
	static std::string runawayCommand(const std::string& arg);
	static std::string runawayReport(bool on);

	// --- BOT_LURE_KITE ---------------------------------------------------------
	// Pack size this bot should gather before engaging, level gate included: the script's
	// column, else the party's or everyone's default; 0 = not armed. Honours the
	// `/cavebot <bot> lure <n>` override.
	uint8_t effectiveMinMonsters(const BotState& bot, const HuntScript* script) const;
	// Full arming test, re-evaluated EVERY tick (see the gate contract in the state
	// block): a dissolved party or a hibernation-time script reroll must disarm on the
	// same tick, not whenever some cleanup site happens to run.
	bool lureEligible(const BotState& bot, const HuntScript* script,
		const std::shared_ptr<Player>& player) const;
	// One pass over the spectator cache that answers three questions at once: how many
	// monsters are aggroed on ME, how many on a PARTY SUPPORT, and how far the tail of
	// my own pack has drifted. Aggro test is getAttackedCreature().
	uint8_t censusLuredPack(BotState& bot, const HuntScript* script, int32_t& outMaxDist,
		int32_t& outNearestDist, uint8_t& outSupportAggro, bool& outSupportContact);
	LureVerdict tickLure(BotState& bot, const HuntScript* script);
	void forceLureEngage(BotState& bot, uint8_t trigger, const char* reason);
	// Alive + aggroed on me or on a party support. Drives the hunt-end lure hold, which
	// must not release into LEAVING while the pack is still on the healer.
	uint8_t lurePackAliveAggroed(BotState& bot, const HuntScript* script);

	// Cornered / drift-capped keep-distance kiting along already-walked waypoints.
	// Returns true if it owns the tick's movement (caller must not walk).
	bool tryKiteBacktrack(BotState& bot, const Position& threatPos, int32_t keepDist);
	// Shared exit: resumes the patrol at the waypoint the bot is standing on.
	void endKiteBacktrack(BotState& bot, bool gaveUp, const char* reason);
	// Blocked in the current direction (no path, or the burst would dive into the pack):
	// reverse if the other end of the window improves distance to the threat, else give up.
	// Returns true if the run continues.
	bool kiteReverseOrGiveUp(BotState& bot, KiteRun& run, const std::vector<Waypoint>& wps,
		const Position& threatPos);
	void endHunt(BotState& bot);
	void abortHunt(BotState& bot, const std::string& reason);
	bool noteHuntAbortLoop(BotState& bot, const Position& pos, const std::string& reason, bool isVirtual); // #97
	void finishResupplyAndReroll(BotState& bot);
	// #276: a pinned bot keeps its hunt script across a resupply (re-arms the same script and
	// heads back out). False = not pinned / no script / script gone; the caller decides then.
	bool pinnedKeepHuntAfterResupply(BotState& bot, const char* site);
	// #384 (bot_hunt.cpp): what the hunt a bot died in becomes, decided at the re-login (death Phase 1
	// end) on the state the bot resumes after the temple chill. [DEATH_RESUME].
	void resumeHuntAfterDeath(BotState& bot);
	// #384 twin (bot_tick.cpp): a bot hibernated during its post-death temple chill (Phase 2). True =
	// still chilling, skip the virtual advance; on expiry it resumes the saved state like the live end.
	bool virtualDeathChillTick(BotState& bot, int64_t now);
	bool findNearestRecoveryRoute(BotState& bot);

	// Player spawn-claim helpers (see playerClaims_)
	bool isScriptPlayerClaimed(uint32_t scriptId, const std::string& spawnGroup);
	const HuntScript* detectClaimableScript(const Position& pos, int32_t& bestDist, const HuntScript*& runnerUp, int32_t& runnerUpDist);
	bool kickSpawnHolder(const HuntScript& script, const std::string& reason, std::string& kickedName);

	// Travel handlers (Phase 5)
	void doTraveling(BotState& bot);
	void startTravel(BotState& bot, uint32_t destTownId);
	// #54 (bot_travel.cpp): a recovery route started by startTravel has ended (live or virtual);
	// pick the journey up again from the town it reached. True = the bot was handed a new
	// journey (TRAVELING) or the stale one was cleared -- the caller must not overwrite the state.
	bool resumeTravelAfterRecovery(BotState& bot, const char* side);
	// #54 watchdog (bot_travel.cpp), awake bots, every tick: see s_travelStallSince.
	void checkTravelStall(BotState& bot);
	// #270: a journey saved as TRAVELING (bot_state_persistence keeps only the destination) resumed
	// from where the bot stands: on the destination's dock it walks into town, in the destination it
	// has arrived, anywhere else it re-plans from its own town's nearest dock. [TRAVEL_RESTORE].
	void restoreTravelJourney(BotState& bot, uint32_t destTownId);
	// #270/#253: boarding needs a landing. A journey without one (travelBoatPos unset) gets its
	// destination's dock, or the temple when the town has none, so the town never changes while the
	// bot stays where it is. Shared by the live at_boat and its virtual twin.
	void ensureTravelLanding(BotState& bot, const char* side);
	// #270: closes a restored journey's telemetry ([TRAVEL_RESTORE] result=sailed|arrived|timeout).
	void noteTravelRestoreResult(BotState& bot, const char* result, const char* side);
	// #392: a journey handed to the virtual sim closes its #383 short-end ladder with a
	// [TRAVEL_LOOP] result=hibernated line (tries > 0 or a bridge walk running). bot_travel.cpp.
	void travelLoopHandOffToVirtual(BotState& bot);
	// #301: a fight that interrupted a journey (s_fightJourney) hands the bot back to TRAVELING with its
	// journey intact; false = no journey to resume. Shared by exitCombat and the virtual twin. [TRAVEL_RESUME]
	bool resumeJourneyAfterFight(BotState& bot, const char* side);
	// #301: the travel handler found no journey clock: the journey's maps were erased outside its ends.
	void noteJourneyStateLost(BotState& bot, const char* side);
	// #427/#428: a journey that has not left yet (walk_to_boat, at_boat, walk_to_shrine) re-checks where the
	// bot IS: already beside the destination's temple (a death respawned it there, a wake or restore put it
	// there) = arrived, never a boat to the town it stands in ([TRAVEL_AT_DEST]); on a crossing's landing
	// while still walking to its portal (the carpet carried it a step early) = crossed ([SHRINE_CROSS]
	// early_carry). True = the phase changed. Shared by doTraveling and virtualAdvanceTraveling.
	bool settleJourneyAtDestination(BotState& bot, const char* side, const char* why);
	// #427: the death chill is over and the bot resumes TRAVELING from its respawn temple: arrived (above),
	// or re-planned from the respawn town when it is no longer the journey's source town. [TRAVEL_RESUME]
	void resumeJourneyAfterDeath(BotState& bot);
	// #282: Feyrist's elemental-shrine crossing (bot_travel.cpp). shrineStand: the "<Town> Shrine"
	// travel position (where `*~shrine:` routes end), x == 0 when the town has no portal. The crossing
	// itself is a waypoint list the route follower (live) and virtualTickCityRoute (virtual) both walk:
	// in = step on the town's earth portal, use the small emerald on the earth shrine; out = use
	// Feyrist's exit shrine, step on the hub flame with shrine_return:<town>.
	Position shrineStand(uint32_t townId) const;
	bool hasTravelAccess(uint32_t townId) const; // any travel position: boat, carpet or shrine
	uint32_t nearestPortalTown(const Position& p) const; // a portal town with a boat, nearest by temple
	std::vector<Waypoint> buildShrineCrossing(uint32_t fromTown, uint32_t toTown) const;
	void beginShrineCrossing(BotState& bot, const char* side);
	void finishShrineCrossing(BotState& bot, const char* side);
	// A wake clears the route (wakeBot), so a bot woken mid-crossing would otherwise finish at once
	// (and be set on the landing). Re-load the crossing at the first waypoint the bot stands by.
	bool resumeShrineCrossing(BotState& bot, const char* side);
	// #296: a journey restored (restart) at the earth hub mid-crossing goes on with the crossing (the gem
	// in, the flame out) instead of restarting from the hub's nearest town. False = not at the hub, or the
	// crossing could not be set up (the caller then re-plans as before). [TRAVEL_RESTORE] action=cross_at_hub.
	bool restoreHubCrossing(BotState& bot, uint32_t destTownId, const char*& srcHow);
	// #296: the #336 Feyrist level rule for the ways in that are not a journey (startTravel holds that
	// gate): a party anchor in Feyrist (a human's invite, `/party`) would stage or teleport a member
	// there. True = refused (a bot under FEYRIST_MIN_LEVEL, not already in Feyrist), with one
	// [FEYRIST_LEVEL_GATE] site=<site> line.
	bool feyristEntryRefused(const BotState& bot, const Position& dest, const char* site);
	void clearShrineTravel(uint32_t guid);
	// #291: Roshamuul's two travel modes (see ROSHAMUUL_TOWN_ID). exitStand: the "<Town> Carpet Exit"
	// travel position (where `*~carpet:` routes end, beside a one-way carpet), x == 0 when none.
	// crossingRoutePOI: the route POI a crossing's stand is reached by ("shrine" or "carpet").
	Position exitStand(uint32_t townId) const;
	static const char* crossingRoutePOI(const ShrineCrossing& c);
	uint8_t pickRoshamuulMode(const BotState& bot, bool inbound, std::string& why) const;
	bool planRoshamuulJourney(BotState& bot, uint32_t destTownId); // true = became a carpet crossing
	void closeRoshamuulTrip(BotState& bot, const char* result, const char* side);
	// Live phase handlers; return true when the phase was theirs.
	bool doShrineTravelPhase(BotState& bot);

	// Floor change (Phase 2)
	void startFloorChange(BotState& bot, bool goDown, const Position& targetPos);
	void handleFloorChange(BotState& bot);
	std::vector<ZTransition> findZTransitions(const Position& center, int32_t radius, bool goDown);
	Position computeFloorChangeDest(const Position& fcPos, bool goDown);
	void resetFloorChange(BotState& bot);
	// #211: an operator `teleport` / `goto` takes the bot over: drop the walk in flight (queue,
	// walk-pause replay, desync track), the floor change and the city route it was following.
	// dropCombat (goto / pin on, which put the bot in IDLE) also drops a fight it was in: the
	// state change alone left attackerId set, which turns the #198 shape and walk pauses off.
	void commandResetWalk(BotState& bot, const std::shared_ptr<Player>& player, bool dropCombat = false);
	// #257: an operator `teleport` takes the bot over: ends its hunt (or hunt-bound travel) in
	// place -- reservation released, party dissolved if it led one, NO temple jump -- so the hunt's
	// teleport-to-patrol-start cannot pull it back. Returns the script id it ended (0 = none).
	uint32_t commandEndHuntInPlace(BotState& bot, const char* why);
	// Returns true = give-up handled (caller must NOT advance fcTransIdx); false = legacy path.
	// `site` tags the [ZBLACKLIST] entry written on the give-up branch, so callers routed through
	// this shared gate keep their own identity in the journal.
	bool fcGiveUpOnPlannedTrans(BotState& bot, const ZTransition& trans, uint8_t maxRetries,
	                            const char* site = "planned_unreachable");
	// Walk as close as the map allows (prefers 0, degrades to maxDist). See definition.
	bool goToClosest(BotState& bot, const Position& target, int32_t maxDist = 3,
	                 WaypointType wpType = WaypointType::NODE);

	// ---- Scoped route planner (bot_nav.cpp) ----
	//
	// The expensive "plan a whole journey" navigation, deliberately kept OFF the per-tick movement
	// path that every bot walks. goTo() is called by ~500 bots per tick, so journey planning there
	// cost a measured 5733ms single-bot dispatcher stall; here it has exactly three callers, all
	// rare by construction — the `/cavebot <bot> goto x,y,z` admin command, the NPC visit, and the
	// fishing trip (the latter two are one weighted choice per reroll interval, and both ship
	// disabled at botNpcVisitPct/botFishPct = 0).
	// That rarity is what replaces rate limiting; do not widen the caller set without replacing it.
	// Named planNpcVisitWalk until it grew past one consumer.
	bool planScopedWalk(BotState& bot, const Position& target, int32_t maxDist = 3);
	// Leg-lifecycle helpers for planScopedWalk. See their definitions in bot_nav.cpp.
	void logPlannerLegSpent(BotState& bot, size_t idxBefore, size_t size, const char* prefix);
	bool plannerLegRebuildExhausted(BotState& bot, const Position& target);
	// Watchdog for the one signal that hid this whole class of bug: nav reports "started" while
	// nothing is queued and the bot does not move. Keyed by guid; {since, lastWarn, at}.
	struct NavStartedIdle { int64_t since = 0; int64_t lastWarn = 0; Position at; };
	std::unordered_map<uint32_t, NavStartedIdle> s_navStartedButIdle;
	void noteNavStartedButIdle(BotState& bot);

	// guid -> the walkTarget the planner owns. SELF-INVALIDATING by design: the consumption site
	// honours the entry only while it still equals bot.walkTarget, so any other subsystem that
	// retargets the bot (bot_hunt.cpp's depot-recovery walk sets walkTarget too) silently drops
	// the planner claim without having to know this map exists. A bare set keyed on guid would
	// have to be cleared at ~40 `hasWalkTarget = false` sites across 8 TUs, and one missed site
	// would hand an unrelated walk to the expensive path.
	std::unordered_map<uint32_t, Position> s_plannerWalk;
	// The hop tier 3 is currently executing, kept SEPARATE from s_plannedFc (which the FC state
	// machine owns) plus the target it was derived for, so a retarget re-plans instead of walking
	// to a stale portal.
	struct PlannerHop {
		ZPlannedHop hop;
		Position forTarget {};
		int64_t blacklistStamp = 0;
	};
	std::unordered_map<uint32_t, PlannerHop> s_plannedHop;
	bool isPlannerWalk(const BotState& bot) const;
	void clearPlannerWalk(uint32_t guid);

	// ---- Same-floor leg: the route expressed as [DOOR, DOOR, …] + destination ----
	// The same shape ensureZLegPlan builds for a portal approach, applied to an ordinary
	// same-floor walk. Each door is a leg boundary because a closed door IS a wall to A* — you
	// cannot compute one path through it — so the route must be segmented there. Unlike chunking,
	// the boundaries sit at real obstacles, and followWaypoints opens each door on arrival.
	struct PlannerLeg {
		std::vector<Waypoint> wps;
		size_t idx = 0;
		uint32_t skipCount = 0;
		Position forTarget {};
		uint8_t z = 0;
	};
	std::unordered_map<uint32_t, PlannerLeg> s_plannerLeg;
	// How many times the planner has rebuilt a leg for the CURRENT target, and which target that
	// is. A leg that exhausts by skipping every waypoint gets re-derived, and plannerLegDoors is
	// deterministic over unchanged geometry — so it finds the identical door and fails identically,
	// forever. Before this, the only thing that ended the cycle was the unrelated 240s stale-target
	// guard, i.e. it was bounded by coincidence rather than by design. Past the cap the planner
	// returns false instead of re-deriving, which hands the caller's own pathFailCount give-up a
	// fast, diagnosable exit.
	struct PlannerLegRebuilds {
		Position forTarget;
		uint32_t count = 0;
	};
	std::unordered_map<uint32_t, PlannerLegRebuilds> s_plannerLegRebuilds;
	static constexpr uint32_t PLANNER_LEG_MAX_REBUILDS = 3;

	// Blocked-walk detector. A queued autowalk step that fails is NOT dropped by the server:
	// creature.cpp re-issues the same blocked step indefinitely (it only sends the player a
	// cancel message, which a bot has no client to receive). So "walk queue is not draining while
	// the bot has not moved" is the only reliable signal, and it is strictly better than a timer:
	// a bot merely shoved aside by another creature still drains its queue.
	struct PlannerStuck {
		Position lastPos {};
		size_t lastQueue = 0;
		int64_t sinceMs = 0;
	};
	std::unordered_map<uint32_t, PlannerStuck> s_plannerStuck;
	// Wall-clock, not a tick count: the per-bot processing rate varies with load and the awake
	// budget, so N ticks is not a fixed duration. 1s is long enough to ride out a passing
	// creature and short enough to feel responsive.
	static constexpr int64_t PLANNER_STUCK_MS = 1000;
	bool plannerWalkBlocked(BotState& bot, const std::shared_ptr<Player>& player);
	// Drop cached routing state and cancel the in-flight walk, KEEPING the planner claim.
	void plannerReplan(BotState& bot, const std::shared_ptr<Player>& player);

	// ---- Shared door-list cache ----
	// Cached per LEG and shared across bots, so the second bot to walk between two points reuses
	// the first one's door discovery. Caching the DOOR LIST rather than the tile path is
	// deliberate, and mirrors why zReachCache_ caches floods rather than routes: a door list is a
	// property of the static map plus door states and stays valid for minutes, whereas a tile
	// path is invalidated constantly by creatures moving, so a shared path cache would hand out
	// stale routes. Reuse is highest on portal→portal legs, which are literally the same two
	// tiles for every bot; start/end legs have bot-specific origins and mostly miss.
	struct DoorPathEntry {
		Position from {}, to {};
		uint32_t level = 0; // #341: the answer depends on the bot's level (level doors)
		std::vector<Position> doors;
		bool reachable = false;
		bool budgetExhausted = false;
		int64_t expiry = 0;
	};
	std::unordered_map<uint64_t, DoorPathEntry> s_doorPathCache;
	uint64_t s_doorPathHits = 0, s_doorPathMisses = 0;
	static constexpr int64_t DOOR_PATH_TTL_MS = 60000;
	static constexpr size_t DOOR_PATH_CACHE_MAX = 512;
	// Planner legs reach much further than the 24-tile door-bridge search, so they get their own
	// bounds sized to PATH_WIDE_DIST rather than reusing Z_DOOR_BRIDGE_*.
	static constexpr int32_t PLANNER_LEG_RADIUS = 200;
	static constexpr uint32_t PLANNER_LEG_BUDGET = 20000;
	// Door-permissive reachability + the doors on the route, in walking order. False means no
	// route was found within the bounds; budgetExhausted distinguishes an unfinished search
	// from an exhausted frontier. Legacy callers retain the same boolean result.
	// `bypassCache` forces a fresh BFS and overwrites the entry. Required after a stall: the walk
	// failed against reality, so re-deriving from a cached answer computed BEFORE the failure
	// returns the identical bad route and the bot loops against it until the 60s TTL expires.
	// `botLevel` gates level doors (#341): a door the bot is under-level for is a wall to the BFS.
	bool plannerLegDoors(const Position& from, const Position& target, uint32_t botLevel, std::vector<Position>& outDoors,
	                     bool bypassCache = false, bool* budgetExhausted = nullptr);
	// Bots whose next plannerLegDoors call must ignore the cache (set by plannerReplan, consumed
	// once by planScopedWalk).
	std::unordered_set<uint32_t> s_plannerForceFresh;
	// First closed-but-openable door standing between `from` and `target`, in walking order.
	bool zFindBlockingDoor(const Position& from, const Position& target, uint32_t botLevel, Position& outDoor);
	// Every door ON the route a bot of `botLevel` can open, in walking order (empty when the way is clear).
	// #344: `outGateRefused` = the BFS walled at least one door for this bot's level / aid.
	bool zFindDoorsOnPath(const Position& from, const Position& target, uint32_t botLevel, std::vector<Position>& outDoors,
	                      bool* outGateRefused = nullptr, bool* outBudgetExhausted = nullptr);

	// ---- #344: level-door gates for the planner and for destination selection ----
	// levelGate_ = the rooms only reachable through a level door, and the level each needs
	// (bot_levelgate.hpp). Built by buildLevelGate() at the end of buildZPortalGraph from the level
	// doors the sweep collected (zLevelDoors_, cached since ZCACHE v19), the flood bitmap and the
	// portal graph.
	botnav::LevelGateIndex levelGate_;
	std::vector<botnav::LevelDoor> zLevelDoors_;
	int64_t levelGateBuildMs_ = 0;
	// #346 item 1: the index is cached in the zgraph cache (v22 section) under levelGateKey_ = the hash of
	// its inputs (botnav::levelGateInputKey + the bitmap's totals). loadZGraphCache stages the section in
	// levelGateCached_; buildLevelGate adopts it when the key matches, else builds and sets
	// levelGateComputed_ so the caller rewrites the cache.
	botnav::LevelGateIndex levelGateCached_;
	uint64_t levelGateCachedKey_ = 0, levelGateKey_ = 0;
	bool levelGateComputed_ = false, levelGateFromCache_ = false;
	std::vector<uint32_t> levelGatePortalRoom_; // [zGraph_ portal index] -> gated room (0 = none)
	std::vector<uint32_t> zPortalHouse_; // [zGraph_ portal index] -> house the portal or its landing is in (0 = none)
	uint32_t levelGatePortalMaxReq_ = 0;       // highest gate of any portal: bots at/above it skip the hook
	void buildLevelGate();
	uint32_t levelGateRoomOf(const Position& p) const;
	// True when `target` sits in a gated room above the bot's level that the bot is not already in.
	// `site` names the caller in the telemetry. Counted in s_levelGateSelSkips when `countSkip`.
	bool levelGateRefuses(const BotState& bot, const Position& target, const char* site, bool countSkip = true);
	// The z-planner's per-bot answer: a floor hop whose same-floor leg the gated door BFS proved
	// unreachable for this bot (a level door the static layers walk through). The planner excludes
	// it for this bot while the bot plans from near `from`; never for another bot (#344 a).
	struct GateRefusedHop {
		uint64_t portalKey = 0;
		Position from {};
		int64_t expiry = 0;
	};
	std::unordered_map<uint32_t, std::vector<GateRefusedHop>> s_gateRefusedHops;
	bool gateRefusedHop(uint32_t guid, const Position& portalPos, const Position& from) const;
	void noteGateRefusedHop(BotState& bot, const Position& portalPos, const Position& from, const char* site);
	uint64_t s_doorGateHopRefused = 0, s_doorGateRepeatHops = 0, s_doorGateTargetRefused = 0, s_doorGatePortalExcl = 0;
	uint64_t s_levelGateSelSkips = 0;
	int64_t s_doorGateHopLogMs = 0, s_levelGateSelLogMs = 0, s_doorGateTargetLogMs = 0;
	// #346: bot.cachedLevel = the Player's level, kept current by every awake tick (and at register /
	// activate / wake). It is what every level reader uses: the door BFS, the planner and selection
	// gates above, the Feyrist gate, chat, and the hunt / party pickers once the bot hibernates. A
	// change drops this bot's verdicts made at the old level (refused hops, per-bot negative plans)
	// and logs [LEVEL_SYNC]. Returns true when the level changed.
	bool syncBotLevel(BotState& bot, const Player& player, const char* site);
	uint64_t s_levelSyncChanges = 0;

	// ---- Synthetic z-leg: the current hop expressed as ordinary WAYPOINTS ----
	//
	// A planned portal hop is walked as [DOOR, DOOR, ...] + one terminal portal waypoint, then
	// handed to the SAME followWaypoints machinery that walks authored hunt and city routes.
	// That machinery already knows how to open a DOOR on arrival, use a LADDER/ROPE, step onto a
	// HOLE/STAIRS, fire a TELEPORT, and use_with a shovel or sewer grate — so multi-floor
	// execution stops being a parallel implementation and becomes a caller of the existing one.
	//
	// Every ZPortalKind maps onto an existing WaypointType, so this needs no ABI change.
	struct ZLegPlan {
		std::vector<Waypoint> wps;
		size_t idx = 0;
		uint32_t skipCount = 0;
		Position forPortalPos {}; // staleness key: the hop this leg was built for
		// #344: the gated door BFS proved this hop unreachable for the bot (a level door). No
		// waypoints; the caller drops the hop and replans, and the planner now excludes it.
		bool gateRefused = false;
	};
	std::unordered_map<uint32_t, ZLegPlan> s_zLegPlan;
	ZLegPlan& ensureZLegPlan(BotState& bot, const Position& from, const botnav::ZPortal& hop);
	// Last-resort leg tier: walk to a blocking door and open it. See definition in bot_nav.cpp.
	bool tryBridgeDoorLeg(BotState& bot, const std::shared_ptr<Player>& player, const Position& target);
	bool tryUseLadder(BotState& bot, const Position& ladderPos, bool goDown);
	void castLevitateSpell(BotState& bot, const Waypoint& waypoint);
	// Returns true iff an extra_data marker (`fish:` / `tool:`) fired. The caller at
	// bot_waypoint.cpp:218 MUST take the action pause on true: the arrival branch does not return
	// for NODE/STAND waypoints, it `continue`s and navigates to the next waypoint on the same
	// tick, which would walk the bot away from the tile it just started working.
	bool handleActionWaypoint(BotState& bot, const Waypoint& waypoint);
	// Parses `<prefix><itemId>` / `<prefix><itemId>@<dx>,<dy>` (tool:) and `<prefix><dx>,<dy>`
	// (fish:). Offsets default to 0,0. Returns false on a malformed payload.
	static bool parseOffsetMarker(const std::string& extra, const std::string& prefix,
	                              int32_t& dx, int32_t& dy, uint16_t& itemId);

	// ============================================================================
	// BOT_SUPPLY_REALISM (bot_supply.cpp) — potions, food, rune crafting, fishing
	// ============================================================================
	//
	// All per-bot and independent: there is NO cap on how many bots do any of these at once
	// (unlike hunting, where activeHunts_ reserves a script to one bot). Nothing here reserves
	// anything, and fishing deliberately holds no approach-tile claim — two bots aiming at the
	// same shore are separated by the same thing that separates them anywhere else, A* treating
	// an occupied tile as blocked.

	// Drink/eat. Called from the OUTER per-bot loop next to doHealing, NOT from processBot:
	// processBot early-returns on death-pause, on every floor change, and on AdvStone trips, so
	// hooking it there would silently skip exactly the states this is supposed to cover.
	void maybeUseSupplies(BotState& bot);

	// Forceable cores behind the automatic behaviours. `force` skips the chance roll and the
	// per-bot interval floor but NOT the things that would make the action illegal (missing item,
	// spell cooldown, hunting). Each fills outMsg with a human-readable result so the /cavebot
	// commands can say exactly why nothing happened instead of failing silently.
	bool tryDrinkPotion(BotState& bot, bool force, bool preferMana, std::string* outMsg = nullptr);
	// #187: the need-driven drinker (mana below the threshold, knight HP, paladin spirit). Runs in
	// the 200 ms heal slot ahead of doHealing. Returns true when a potion was used.
	bool maybeNeedPotion(BotState& bot);
	// #515 r3: stone skin amulet / might ring in the Soul War spawns, re-equipped as each one breaks.
	void maybeDangerGear(BotState& bot);
	// #187: drop the empty flasks the potions produced, every botFlaskDropIntervalSec.
	void maybeDropFlasks(BotState& bot);
	uint32_t throwFishBack(BotState& bot, const Position& water, const char* why); // #474
	// #187: true when the legacy instant mana refills still apply (botManaPotionEnable=false).
	bool legacyManaRefill() const { return !livenessCfg_.manaPotionEnable; }
	// #187: an attack spell may spend mana only down to botAttackManaReservePct of the pool
	// (knights: the larger of it and botKnightAttackManaReservePct). Both default to 0 since the
	// owner decision of 2026-12-09: no vocation holds mana back for heals, because a bot can always
	// drink more potions. A non-zero value restores the old reserve (was 20 / knights 50).
	bool attackManaOk(const std::shared_ptr<Player>& p, uint32_t cost) const {
		if (legacyManaRefill()) return true;
		int32_t pct = livenessCfg_.attackManaReservePct;
		if (const auto v = p->getVocationId(); v == 4 || v == 8) pct = std::max(pct, livenessCfg_.knightAttackManaReservePct);
		return static_cast<uint64_t>(p->getMana()) >= cost + static_cast<uint64_t>(p->getMaxMana()) * static_cast<uint64_t>(pct) / 100;
	}
	// #510: can the bot pay for this attack spell right now (mana within the attackManaOk reserve,
	// soul)? Cooldowns are checked by the selectors themselves. The selectors (selectAoeSpell,
	// selectAttackSpell, the party AoE tile scorer) skip a spell that fails, so castAoeSpell /
	// the single-spell cast never refuse an unaffordable winner and leave the slot empty
	// ([AOE_FALLBACK] to=none, live 2026-12-09: an EK at 0-20 % mana "fell back" every tick).
	// `site` != nullptr records the skip ([SPELL_SKIP] reason=nomana|nosoul + 60 s summary).
	bool attackSpellAffordable(BotState& bot, const std::shared_ptr<Player>& p, const ResolvedSpell& spell,
		const char* site);
	// Same for a rune (executeRune's own mana check; soul from the rune spell).
	bool attackRuneAffordable(BotState& bot, const std::shared_ptr<Player>& p, uint16_t runeId, const char* site);
	// #510 [SPELL_SKIP] reason=... detail line (5 s per bot+reason) + the 60 s window counters.
	void noteSpellSkip(BotState& bot, const char* reason, const std::string& words, const char* site,
		uint32_t cost = 0);
	// Mana cost of the strongest routine (cd <= HEAL_LONG_CD_THRESHOLD_S) heal spell the bot's
	// level allows -- what doHealing would cast first. 0 = none.
	uint32_t routineHealSpellCost(const std::shared_ptr<Player>& p, uint8_t baseVoc) const;
	// #187: credit a woken bot the mana it would have regenerated while hibernated.
	void creditWakeMana(BotState& bot, const std::shared_ptr<Player>& player);
	bool tryEatFood(BotState& bot, bool force, std::string* outMsg = nullptr);
	bool tryCraftRune(BotState& bot, bool force, std::string* outMsg = nullptr);
	// Sends the bot on a fishing trip right now, exactly as a winning POI reroll would.
	bool forceFishingTrip(BotState& bot, std::string& outMsg);
	// Stable storage for the BotPOI a forced trip points currentPOI at — the reroll path uses
	// bot_poi.cpp's s_dynamicPOIs slot, which is file-static there and not reachable from here.
	std::unordered_map<uint32_t, BotPOI> s_forcedFishPoi;

	// The ONE food list. It used to be duplicated — kFoods here and two hand-typed seed() calls
	// in equipBot — and the two silently disagreed: the picker rolled cheese/meat that were never
	// seeded, so half of all attempts failed. That is not just log noise, because tryEatFood
	// re-arms the 60s interval BEFORE checking inventory, which halved the real eating cadence.
	// equipBot loops over this same array, so the seed set and the pick set cannot drift again.
	// Plain foods only: no vocation or level gate in foods.lua, so any bot can eat any of them.
	static constexpr uint16_t kBotFoods[] = {
		3582,  // ham
		3602,  // brown bread
		3577,  // meat
		3607,  // cheese
	};
	// s_pendingFishSpot is declared next to FishingSpot itself (below), which this block predates.
	// Conjure the bot's signature rune/ammo. Same outer-loop slot. Returns true iff a rune was
	// actually conjured, so the caller can skip the support-spell attempt in the same slot —
	// one spell per bot per slot, never a double cast.
	//
	// SCOPE (changed 2026-08-03): rune crafting is no longer "any awake state except hunting".
	// It fires only when the bot is genuinely IDLE IN PLACE for >RUNE_IDLE_MIN_MS, or while it
	// is actively FISHING. A player conjures runes standing around town or waiting on a fishing
	// spot — not while walking somewhere. The vacated "everywhere but hunting" slot now belongs
	// to the support spells below.
	bool maybeCraftRunes(BotState& bot);

	// ---- Idle-in-place clock ----
	// Engine-local, NOT a BotState field (BotState is the ABI boundary), and deliberately NOT
	// reusing BotState::fidgetStationarySince: that one is maintained only inside maybeFidgetDrop,
	// which runs from doIdle/doDwelling only, so it goes stale the moment a bot leaves those two
	// states and cannot back a 10s threshold.
	//
	// Updated from the SAME outer-loop slot as the supply hooks — the only slot that runs for
	// every awake bot in EVERY state, which is exactly what a stationary clock needs.
	struct IdleStationary {
		int64_t since = 0;   // when the current continuous idle stop began; 0 = not idle
		Position at;         // position at the last sample — the load-bearing reset check
	};
	std::unordered_map<uint32_t, IdleStationary> s_idleStationary;
	void updateIdleStationaryClock(BotState& bot);
	bool isIdleInPlaceFor(const BotState& bot, int64_t ms) const;

	// ============================================================================
	// Ambient support spells (bot_supply.cpp) — any awake state EXCEPT hunting
	// ============================================================================
	//
	// The behaviour rune crafting used to have. Self-target, non-aggressive instants from the
	// support/healing groups: haste, light, magic shield, invisibility, regeneration, heals and
	// cures. Cast while travelling, walking a POI route, visiting an NPC, idling or fishing —
	// listWalkDir is deliberately NOT checked, because a bot keeping utani hur up on the road is
	// the whole point. Verified: a non-aggressive self-target instant never touches listWalkDir,
	// stopWalk, cancelNextWalk, stopEventWalk or setNextActionTime, so casting mid-step cannot
	// disturb the walk (the older "conjuring mid-step would cancel the walk" comment in
	// tryCraftRune was wrong on its premise).
	//
	// NO condition gating: a bot may re-cast a buff it already has, or a cure for a condition it
	// does not have. Both are harmless — Creature::addCondition refreshes a same-(type,id,subId)
	// condition in place rather than stacking it, and a dispel with nothing to dispel is a no-op.
	// Pacing therefore comes entirely from the interval + chance roll.
	struct SupportSpell {
		std::string words;
		uint32_t level = 0;
		uint32_t vocMask = 0;  // bit per base vocation id
	};
	std::vector<SupportSpell> resolvedSupport_[BOT_VOC_SLOTS];  // indexed by base vocation (kBotBaseVocs)
	void buildSupportSpellTables();                 // walks the live registry; called from loadHuntData
	bool trySupportSpell(BotState& bot, bool force, std::string* outMsg = nullptr);
	bool maybeSupportSpell(BotState& bot);
	// `/cavebot <bot> supportlist` — the bot's pool with a per-entry reason it is ineligible now.
	std::string describeSupportPool(const BotState& bot) const;

	// One conjure spell per bot, fixed at registration. Real players conjure their preferred
	// rune repeatedly rather than cycling all nine a paladin can cast, and it keeps each bot's
	// output to a single stackable item id.
	struct ConjureSpell {
		std::string words;
		uint16_t conjureId = 0;   // what it produces (pre-seeded so it stacks)
		uint16_t reagentId = 0;   // 0 or 3147; anything else means it eats a real item
		uint32_t level = 0;
		uint32_t vocMask = 0;     // bit per base vocation id
	};
	std::vector<ConjureSpell> conjureSpells_;
	void buildConjureTables();                 // parses data/scripts/spells/conjuring/*.lua
	const ConjureSpell* signatureConjure(const BotState& bot) const;

	// Per-bot pacing. Engine-internal maps rather than BotState fields, for the same reason the
	// fishing run is: BotState is the ABI boundary.
	std::unordered_map<uint32_t, int64_t> s_nextPotionMs;
	// #187: combat/need-driven potion pacing, next empty-flask drop, and when a bot hibernated
	// (wake mana is credited for the time nobody could see it).
	std::unordered_map<uint32_t, int64_t> s_nextNeedPotionMs;
	std::unordered_map<uint32_t, int64_t> s_nextFlaskDropMs;
	std::unordered_map<uint32_t, int64_t> s_hibernatedAtMs;
	// #187: last mana % seen by the heal slot, so a death can say whether the bot ran dry.
	std::unordered_map<uint32_t, int32_t> s_lastManaPct;
	std::unordered_map<uint32_t, int64_t> s_nextFoodMs;
	std::unordered_map<uint32_t, int64_t> s_nextRuneCraftMs;
	std::unordered_map<uint32_t, int64_t> s_nextSupportSpellMs;

	// ---- Fishing run: a 3-phase sub-activity keyed by guid ----
	// Deliberately NOT fields on BotState: that struct is the ABI boundary, so putting it there
	// would force a full rebuild for every later tweak.
	enum class FishPhase : uint8_t { TRAVEL = 0, FISHING = 1, RETURNING = 2 };
	struct FishingRun {
		FishPhase phase = FishPhase::TRAVEL;
		Position water, stand, home;
		int64_t until = 0;        // when the casting session ends
		int64_t nextCastMs = 0;
		uint32_t casts = 0;
		// NB: rune crafting keys off phase == FISHING (isAmbientFishing below), not off the run
		// merely existing — TRAVEL and RETURNING are ordinary walks and must not qualify.
		// Deadline for closing the last few tiles onto `stand`. POI arrival fires within
		// POI_ARRIVAL_DIST (3), and from three tiles short the cast is usually still legal, so
		// without this the bot simply fishes from wherever it happened to stop — which throws away
		// the whole point of choosing the closest walkable tile to the water. Bounded so an
		// occupied or newly-blocked stand tile costs a few seconds, not the session.
		int64_t approachUntil = 0;

		// ---- Self-defense against monsters (a sub-state of the FISHING phase) ----
		// A bot standing at the shore while something chews on it reads as a bug — the exact
		// complaint the ice-fishing session already answers by bailing (see tickIceFishSession).
		// Ambient fishing instead FIGHTS BACK and resumes casting, because unlike ice fishing it
		// owns a multi-minute session, a spot claim and a walk home that are all worth keeping.
		// Deliberately NOT a COMBAT state transition: the guard in processBot tears the whole run
		// down the moment the bot leaves DWELLING, so entering COMBAT would abandon the trip.
		uint32_t defendTargetId = 0;  // monster being fought right now (0 = not engaged)
		// Per-ENGAGEMENT clock, reset on every new target. Chained attackers from a pack must each
		// get a fresh abort budget, or the third one inherits a nearly-spent timer.
		int64_t defendSinceMs = 0;
		// Combat time owed back to `until`, accumulated per kill and paid out on resume, so a
		// fishing trip is not silently consumed by the fights it had to win.
		int64_t defendOwedMs = 0;
		uint32_t defendKills = 0;     // telemetry
	};
	// ========================================================================
	// BOT_AMBIENT_ROAM — bots staged just off a player's screen that wander
	// nearby reachable tiles, across floors, dwelling at each stop.
	//
	// Modelled on FishingRun directly above: a per-guid side table driven from
	// doIdle/doDwelling, NOT a new BotAIState. A roamer is an ordinary IDLE or
	// DWELLING bot to every other subsystem, which is what lets it keep normal
	// combat, chat, supply and hibernation behaviour for free.
	// ========================================================================
	enum class RoamPhase : uint8_t { WALKING, DWELLING };

	// Staging band, in tiles from the anchor. The client viewport is 8 wide by 6 tall with an
	// asymmetric +1 on the east/south edges, so with the off-screen margin the "seen" box reaches
	// 11 tiles east. 13 is the first ring that clears it on every axis, and safe placement can
	// still spiral up to 3 tiles toward the anchor — which is why the injector asks for a wider
	// margin rather than trusting this floor alone. 19 keeps the walk-in down to a few seconds.
	static constexpr int32_t ROAM_STAGE_MIN_DIST = 13;
	static constexpr int32_t ROAM_STAGE_MAX_DIST = 19;
	// How far a fight may drag the bot from where it engaged before it stops chasing. Anchored to
	// the engagement point and NOT to the leg destination: a leg dest can be twenty tiles away, so
	// leashing against it would let a chase cross the whole region, possibly straight at the player.
	static constexpr int32_t ROAM_DEFEND_LEASH = 7;
	// A position change larger than this between consecutive ticks is a teleport, not a walk.
	// Above any legitimate step (the walk scheduler moves one tile) and above the multi-step burst
	// chaseTarget can issue, so an ordinary fight never reads as displacement.
	static constexpr int32_t ROAM_DISPLACE_TILES = 10;
	// How soon to retry after a leg pick comes up empty. Short, because the usual cause is a
	// transient region-cache miss rather than a bot with nowhere to go.
	static constexpr int64_t ROAM_LEG_RETRY_MS = 1500;
	// How long a retiring roamer may keep walking while it looks for somewhere out of view. On
	// expiry it stops being ours anyway -- endRoamSession refuses to hibernate an observed bot, so
	// the worst case is a bot left awake under normal AI, never a body vanishing on screen.
	static constexpr int64_t ROAM_RETIRE_MAX_MS = 45000;
	// Flood-cache tuning. A flood result is TERRAIN, which does not change, so it is cached far
	// longer than the region that consumes it: the region expires quickly to follow a moving
	// player, then re-derives itself from floods that are still perfectly valid.
	static constexpr int64_t ROAM_FLOOD_TTL_MS = 120000;
	static constexpr size_t ROAM_FLOOD_CACHE_MAX = 512;
	// Each admitted portal costs one extra flood on a cold build.
	static constexpr uint32_t ROAM_MAX_PORTAL_FLOODS = 6;
	static constexpr size_t ROAM_REGION_CACHE_MAX = 64;

	// Why a session can end. Drives both the release policy and the [ROAM] telemetry tag.
	enum class RoamEnd : uint8_t {
		NO_ANCHOR,    // player left the neighbourhood → hibernate + restore home
		SESSION_TTL,  // rotation, so the same faces don't orbit a stationary player forever
		FAILSTREAK,   // too many unroutable legs
		REGION_GONE,  // the reachable region evaporated (floor change under us, map edge)
		INVARIANT,    // something else took the bot (admin, party, gang)
		SPAWN_CLAIMED,// a hunt started around it — its own reason, not a borrowed NO_ANCHOR, or
		              // evictions and genuine anchor departures become one number in the summary
	};

	struct RoamRun {
		RoamPhase phase = RoamPhase::WALKING;
		Position dest;      // current leg target
		// Pre-injection position. Restored on release so the feature does not, over hours,
		// drain the distributed population into the places players stand.
		Position homePos;
		Position lastSeenPos;      // displacement detection (GM teleport, /cavebot teleport)
		uint32_t anchorClusterIdx = 0;
		int64_t startedMs = 0;     // session TTL base
		int64_t phaseSinceMs = 0;
		int64_t dwellUntilMs = 0;
		uint32_t legs = 0;
		uint8_t failStreak = 0;
		// SUSPENDED covers PvP combat and conscription: the session is not torn down, because a
		// bot that fought and won should go back to wandering, and because tearing down while the
		// bot stays awake is what stranded the reserve in an earlier revision.
		bool suspended = false;
		// A session that WANTS to end but cannot yet, because the bot is on somebody's screen.
		// Hibernating there would delete the body in plain view -- the same pop-out at the near end
		// that off-screen staging avoids at the far end. A retiring roamer keeps walking, preferring
		// destinations out of view, and is retired the moment it is unobserved.
		bool retiring = false;
		RoamEnd retireWhy = RoamEnd::SESSION_TTL;
		int64_t retireSinceMs = 0;
		// ---- monster self-defense (ported from FishingRun; see tickRoamDefense) ----
		uint32_t defendTargetId = 0;
		int64_t defendSinceMs = 0;
		Position defendOrigin;     // leash anchor = where the bot stood when it engaged
		uint32_t defendKills = 0;
	};
	std::unordered_map<uint32_t, RoamRun> s_roam;

	// Accounting ledger, deliberately OUTLIVING the behavioural session above.
	// A bot that stops roaming but stays awake near the player still occupies the reserve slot it
	// was granted; dropping it from the count the moment its session ended would make the slot
	// look free while the bot still consumed density, and the next injection would push the ring
	// over its true ceiling. Erased only when the bot is no longer awake-and-active.
	struct RoamLedgerEntry { int64_t grantedMs = 0; };
	std::unordered_map<uint32_t, RoamLedgerEntry> s_roamLedger;

	// A cached, shared, bounded set of tiles reachable from an anchor — the "where may a roamer
	// walk" oracle. One per anchor, reused by every roamer serving it; rebuilding per bot is what
	// would make the flood cost scale with roamer count instead of with player count.
	struct RoamRegion {
		Position anchor;
		// Every vetted reachable tile: walkable, connected to the anchor, not a house interior,
		// not a doorway. Serves BOTH leg destinations and staging candidates — staging is derived
		// at injection time rather than cached, because off-screen-ness depends on where every
		// anchor is standing right now and would go stale inside the region's own TTL.
		std::vector<Position> dests;
		int64_t builtMs = 0;
		int64_t expiryMs = 0;
		uint32_t cells = 0;    // telemetry: flooded cells
		uint32_t portals = 0;  // telemetry: admitted cross-floor portals
		int64_t buildMs = 0;   // telemetry: wall time of the last cold build
	};
	std::unordered_map<uint64_t, RoamRegion> roamRegions_;  // packed anchor tile key → region
	// Private on purpose: sharing zReachCache_ would publish radius-20 flood sets under keys the
	// z-planner also uses (its cache key is the origin tile alone, TTL 10 minutes), handing
	// zPlanFullRoute a truncated world view and manufacturing false "no route" verdicts.
	std::unordered_map<uint64_t, std::pair<ZReachSet, int64_t>> roamReachCache_;
	uint64_t roamReachHits_ = 0, roamReachMisses_ = 0;
	int64_t lastRoamRegionBuildTick_ = 0;  // one cold build per tick, server-wide

	// Synthetic anchor for headless testing. The feature is inert without a real player or a
	// cast-watched bot, neither of which exists in an automated run, so this is a deliverable
	// rather than a convenience — see /cavebot _global roamanchor.
	Position roamDebugAnchor_;

	const RoamRegion* getRoamRegion(const Position& anchor);  // bot_zgraph.cpp (LocalReach scope)

	// BOT_ROUTE_SPLICE. Elides z-excursion detours (walk into the temple, walk straight back out)
	// from a city-route waypoint list, in place; returns waypoints removed. Defined in
	// bot_zgraph.cpp because its three map-backed gates sit at file scope there — same reason
	// getRoamRegion lives there for LocalReach. Player-free on purpose: loadCityRouteCore runs for
	// hibernated bots too, and a probe needing a Player would splice only for awake ones.
	// `outLog` collects one line per accepted splice, `rejectLog` one per declined window with the
	// gate that declined it; both optional (the /cavebot audit passes both).
	size_t spliceRouteDetours(std::vector<Waypoint>& wps, const std::string& tag,
	                          std::vector<std::string>* outLog = nullptr,
	                          std::vector<std::string>* rejectLog = nullptr);

	// Spliced form of `original`, or `original` when there is nothing to splice. Never mutates the
	// graph's own vector: /cavebot csv dumps cityRouteGraphs_ directly and its parity gate is
	// byte-identical output. bot_data.cpp.
	const std::vector<Waypoint>* spliceRouteCached(uint32_t townId, const std::string& key,
	                                               const std::vector<Waypoint>& original);
	// Precompute every authored direct pair at load, so no gate ever runs on a tick. Chains are
	// per-bot randomised, cannot be enumerated, and splice lazily through the same cache.
	void spliceCityRoutesAtLoad();

	// BOT_TRAVEL_ARRIVE_MIX. Per-town lists of what a landing bot can be sent to besides the
	// depot and temple, built once at load from the route graph. Pure graph data — no map
	// queries — so it has no ordering constraint against the map-dependent builders.
	// (TravelArriveTargets itself is defined beside its member below: a member's TYPE must be
	// declared before the member, even inside a class.)
	void buildTravelArriveTargets();
	// Roll the arrival POI for a journey about to start. Player-free; called from startTravel.
	std::string pickTravelArrivalTarget(const BotState& bot, uint32_t destTownId) const;
	void noteTravelArrivalClass(const std::string& poi);
	void tickAmbientRoam(int64_t nowMs);                      // supervisor, from tick() top
	bool tickRoamSession(BotState& bot);                      // from doDwelling; true = owned tick
	bool roamDriveWalk(BotState& bot);                        // from doIdle; true = owned tick
	bool tryRoamArrival(BotState& bot);                       // pre-consumption arrival hook
	bool tickRoamDefense(BotState& bot, RoamRun& run);        // monster self-defense
	void clearRoamDefense(BotState& bot, RoamRun& run);
	bool roamPickNextLeg(BotState& bot, RoamRun& run);
	bool injectRoamBot(size_t clusterIdx, int64_t nowMs);
	void endRoamSession(BotState& bot, RoamEnd why);
	bool roamSessionInvariantsHold(BotState& bot, const RoamRun& run) const;
	void sweepRoamLedger(int64_t nowMs);
	static const char* roamEndName(RoamEnd why);
	std::string buildRoamReport();
	bool isRoaming(uint32_t guid) const { return s_roam.count(guid) != 0; }
	// A roam session that is actually DRIVING the bot. A suspended session is deliberately NOT
	// counted: the supervisor skips suspended runs (including their TTL), so treating one as
	// active in doActivityReroll would freeze that bot's rerolls indefinitely.
	bool isRoamingActive(uint32_t guid) const {
		auto it = s_roam.find(guid);
		return it != s_roam.end() && !it->second.suspended;
	}
	// Mirrors isFishDefending: castSpell forces single-target while this is true, because the
	// AoE bystander check is gated on a PLAYER target and a roamer fights amid town crowds.
	bool isRoamDefending(uint32_t guid) const {
		auto it = s_roam.find(guid);
		return it != s_roam.end() && it->second.defendTargetId != 0;
	}

	std::unordered_map<uint32_t, FishingRun> s_fishing;
	void startFishingRun(BotState& bot);       // called from the WATER POI-arrival branch
	bool tickFishingRun(BotState& bot);        // true = consumed the tick
	void clearFishingRun(uint32_t guid);       // every interruption path + normal completion
	bool isFishing(uint32_t guid) const { return s_fishing.count(guid) != 0; }
	// True only while the bot is actively fighting a monster that attacked it at the shore.
	// castSpell reads this to force single-target (see the singleTargetOnly latch): the AoE
	// bystander check there is gated on a PLAYER target, so a monster-target wave at a town
	// shoreline — the most bystander-dense place a bot ever fights — would go out unchecked.
	bool isFishDefending(uint32_t guid) const {
		auto it = s_fishing.find(guid);
		return it != s_fishing.end() && it->second.defendTargetId != 0;
	}
	// Nearest monster whose current target is THIS bot. Not "any monster nearby" on purpose —
	// that would send fishing bots off to pick fights instead of defending themselves.
	std::shared_ptr<Creature> pickFishingThreat(const BotState& bot) const;
	// Drives one tick of the fight. True = it owned the tick (caller returns true).
	bool tickFishingDefense(BotState& bot, FishingRun& run);
	// Drop the engagement (engine target, follow, huntTargetId, chase pacing) without disturbing
	// the rest of the run. Safe on a bot that is not engaged.
	void clearFishingDefense(BotState& bot, FishingRun& run);
	// The ONE way a run leaves the shore for home. Extracted from the session-end path because a
	// bare `phase = RETURNING` does nothing: tickFishingRun returns false for any phase but
	// FISHING, so the walk is really this whole block of state (walkTarget/IDLE/planner claim).
	void beginFishingReturn(BotState& bot, FishingRun& run, const char* reason);
	// Chase ceiling, measured from the stand tile — a bot that follows a fleeing monster across
	// the map has abandoned its spot in everything but name.
	static constexpr int32_t FISH_DEFEND_LEASH = 7;
	// Per-engagement fight budget. Long enough for a bad matchup, short enough that a bot cannot
	// be pinned at one shore forever by something it cannot kill.
	static constexpr int64_t FISH_DEFEND_MAX_MS = 90000;
	// Below this, stop fighting and walk home. doHealing runs at 200ms for every awake bot
	// regardless of state, so the walk is survivable.
	static constexpr int32_t FISH_DEFEND_RETREAT_HP_PCT = 35;
	// Stricter than isFishing: true only while the bot is STANDING AT the water casting its rod.
	// This is the second of the two gates that let a bot conjure runes (the other is the idle
	// clock) — a fishing bot legitimately still holds hasWalkTarget/currentPOI pointing at its
	// water POI, which the idle clock correctly treats as an errand, so fishing needs its own test.
	bool isAmbientFishing(uint32_t guid) const {
		auto it = s_fishing.find(guid);
		return it != s_fishing.end() && it->second.phase == FishPhase::FISHING;
	}

	// ---- The ONE cast ----
	// Every tool-on-ground use in the engine goes through here: ambient fishing, ice fishing, and
	// any `tool:` waypoint marker. Creates a TEMP tool exactly like the machete/rope/shovel paths
	// (bot_tick.cpp handleActionWaypoint, the FC machine) instead of pulling a real one out of the
	// bag — the Lua actions never consume or transform the tool, so a temp item drives the very
	// same server path a player's click drives. Faces the target and resolves the target's GROUND
	// stackpos so STACKPOS_USETARGET picks the ground and not something lying on top of it.
	// Returns false only if the item could not be created or the action refused it; the caller
	// decides what that means (ambient tears down its run, ice ends its session).
	// #288: a shovel or machete aims at the stone pile / grass on the tile (botFindTileItem), not
	// at the ground under it; `hitId` receives the id it aimed at (0 = fell back to the ground).
	bool castToolAt(BotState& bot, uint16_t toolId, const Position& target, uint16_t* hitId = nullptr);
	// #288: a hunt-route obstacle (shovel hole, machete grass, map-object use_with), crossed with
	// the real player action handlers. One journal line per attempt: [OBSTACLE].
	void noteObstacle(BotState& bot, const char* type, const Position& pos, const char* result,
	                  uint16_t itemId = 0);
	// #443: one shovel use on a pile, as it came out: `[SHOVEL] site= pos= id= result=fell|opened|used|fail
	// from= at=`. `id` is what the shovel aimed at (0 = no pile found, it hit the ground), `from` where
	// the bot stood before the use; result `fell` = the bot changed floor (a ground pile, or a scripted
	// pile's teleport such as 1822 at 33222,31100,7).
	void noteShovelUse(BotState& bot, const char* site, const Position& pile, uint16_t hitId, bool used,
	                   const Position& from);
	// #288: a use_with whose item is a map object (gate mechanism, lever, door, wagon) -- not a tool
	// in the bag. Uses that object in place, from an adjacent tile, like a player clicking it.
	bool useMapObjectAt(BotState& bot, uint16_t itemId, const Position& wp);
	// #288: a `hole` waypoint on a stone pile (or the Ankrahmun dig sand): dig it with the shovel
	// from an adjacent tile; onUseShovel drops the bot a floor. PENDING = not through yet (stepped
	// off the pile, sand did not open, the use was refused) -- hold the waypoint and retry.
	enum class HoleDigStep : uint8_t { NOT_DIGGABLE, FELL, PENDING };
	HoleDigStep digHoleWaypoint(BotState& bot, const std::shared_ptr<Player>& player, const Waypoint& waypoint);
	// #271: a use_with on a Farmine elevator lever. The bot gets onto the platform first (waits while
	// another body stands on it), then pulls until it rides (a "used" lever needs two pulls).
	// NOT_ELEVATOR = not an elevator use (the caller does what it always did); PENDING = hold the
	// waypoint and come back; RODE = on the far floor now; FAILED = budget spent (advance as before).
	enum class ElevatorStep : uint8_t { NOT_ELEVATOR, PENDING, RODE, FAILED };
	ElevatorStep rideElevatorLever(BotState& bot, const std::shared_ptr<Player>& player, const Waypoint& waypoint);

	// ---- Ice fishing: a hold-in-place session driven by a `fish:` waypoint marker ----
	// Distinct from FishingRun on purpose. FishingRun owns bot.walkTarget/dwellUntil/planner
	// claims and walks the bot through a multi-minute TRAVEL->FISHING->RETURNING trip; this is a
	// few seconds of standing still at a hunt waypoint the bot already reached, after which the
	// patrol must continue. Sharing the struct would mean ice-only fields on it and dragging ice
	// sessions through ambient-only interruption logic that assumes a trip.
	struct IceFishSession {
		Position target;        // the ice tile (7200 closed / 7236 open)
		int64_t endsAtMs = 0;   // hard deadline — the safety net the design rests on
		int64_t nextUseMs = 0;
		uint16_t casts = 0, picks = 0;
		// Manual sessions (`/cavebot <bot> fishice`) run until the hole actually closes rather
		// than for a patrol-sized slice, so an admin watching gets the whole pick->catch cycle
		// instead of a session that may expire mid-way on an unlucky roll. endsAtMs is still set,
		// as a safety cap only.
		bool untilClosed = false;
	};
	std::unordered_map<uint32_t, IceFishSession> iceFishing_;
	void beginIceFishSession(BotState& bot, const Position& target, bool untilClosed = false);
	// `/cavebot <bot> fishice [waypoint]` — adjacent ice, or jump to the nearest `fish:` waypoint.
	std::string forceIceFish(BotState& bot, bool useWaypoint);
	bool tickIceFishSession(BotState& bot);    // true = hold position, session still running
	void endIceFishSession(BotState& bot, const char* reason);
	bool isIceFishing(uint32_t guid) const { return iceFishing_.count(guid) != 0; }

	// ---- TRUE MULTI-FLOOR (bot_zgraph.cpp) ----
	void buildZPortalGraph(); // whole-map scan (live tiles + BasicTile cache), called from loadHuntData
	// Portal-graph disk cache. Rebuilding costs ~21s synchronously on the dispatcher thread,
	// freezing the whole server on every /cavebot reload; the graph depends only on the map,
	// so it is persisted and reloaded. Keyed on map size+mtime — if that cannot be read we
	// rebuild rather than risk a stale graph mis-routing every bot.
	bool loadZGraphCache();
	void saveZGraphCache();

	// ---- BOT_SUPPLY_REALISM: fishing-spot index (built in bot_zgraph.cpp) ----
	//
	// A fishable water tile plus a vetted tile to stand on. Harvested from buildZPortalGraph's
	// existing whole-map sweep (the ground-id read is already paid for there) and persisted in
	// the same disk cache, so /cavebot reload LOADS it rather than rescanning. Doing this as a
	// standalone Map::getTile pass would materialize tiles out of the BasicTile cache — see
	// bot_zgraph.cpp's header on why that costs hundreds of MB.
	struct FishingSpot {
		Position water;   // the tile the rod is used on
		Position stand;   // walkable, never a floor-change tile; NOT required to be adjacent to
		                  // water — anywhere within Actions::canUseFar's <7,5> box with clear LOS
		                  // to `water` qualifies (see findNearbyFishingSpot in bot_zgraph.cpp)
		uint32_t townId = 0;
	};
	std::unordered_map<uint32_t, std::vector<FishingSpot>> fishingSpots_; // townId -> spots
	// The spot chosen when a trip STARTED, carried through the walk so arrival uses the vetted
	// water/stand pair instead of re-deriving one from wherever the bot happened to halt.
	// POI_ARRIVAL_DIST is 3, so "arrived" can be three tiles off the stand tile, and re-deriving
	// there throws away the index's walkability + line-of-sight vetting.
	std::unordered_map<uint32_t, FishingSpot> s_pendingFishSpot;
	// ---- Per-bot claims on the stand AND the water tile ----
	// Fishing shipped with NO reservations, matching every other supply behaviour — a deliberate
	// choice, reversed here because two bots can otherwise cast into the same water from two
	// different stands (A* collision only ever kept them off the same STAND tile).
	// ONE map for both roles: a stand tile must pass zWalkableAt and a water tile must pass
	// zCellIsClearWater, and fishable water ids are blockSolid — which is exactly what makes
	// zWalkableAt reject them — so no tile can ever hold both roles and the keys cannot collide.
	struct FishClaim {
		uint32_t guid = 0;
		int64_t expiresAt = 0;
	};
	// Must outlast the WHOLE round trip, the same lesson APPROACH_RESERVE_MS' own comment records:
	// the walk out (up to the 240s planner budget) + up to botFishDurationMaxSec (420s) of casting
	// + the walk home (the RETURNING leg re-claims the planner, another 240s). 900s + 60s slack.
	static constexpr int64_t FISH_CLAIM_MS = 960000;
	std::unordered_map<uint64_t, FishClaim> s_fishClaims; // botTileKey(stand|water) -> claim
	// True when the stand OR water tile is claimed by a DIFFERENT bot. Read-only, so it is safe
	// from selectFishingSpot/findNearbyFishingSpot's const context; byGuid lets a bot re-check a
	// spot it already holds without blocking on itself.
	bool isFishSpotClaimed(const FishingSpot& spot, uint32_t byGuid) const;
	// Stamps both tiles. Mutates, so it is never called from the const query path — the call sites
	// are bot_poi.cpp's candidate block and forceFishingTrip.
	void claimFishingSpot(uint32_t guid, const FishingSpot& spot);
	// Drops every claim this guid holds — keyed by guid like releaseNpcApproach, so no caller ever
	// has to remember which tiles it took. Safe on a bot holding none.
	void releaseFishingSpot(uint32_t guid);

	uint32_t zFishDropped_ = 0; // spots removed by the component reachability filter (telemetry)
	void buildFishingSpotIndex(const std::vector<Position>& waterCells);
	// Live nearest-CASTABLE-water search around a position, expanding-ring, same floor only. This
	// is the AUTHORITY for which tile a bot casts at; the prebuilt index above is only a coarse
	// "which town has water" travel hint. Rings outward over WALKABLE STAND tiles (starting at the
	// bot's own position), and for each ring checks the whole Actions::canUseFar <7,5> throw box
	// for clear water rather than only the water's 8 immediate neighbours — a bot need not touch
	// the water to fish it. Uses the non-materializing BasicTile primitives for classification and
	// only spends a materializing LOS probe on cells that already passed that filter (bounded by
	// FISH_LOS_PROBE_BUDGET in bot_zgraph.cpp), so a bot already near a shore pays almost nothing.
	// Radius 20 bounds the STAND search only — actual water can be up to 7/5 tiles further out —
	// and sits well inside the precedent set by Z_DOOR_BRIDGE_RADIUS (24).
	//
	// Two phases since the shore-hugging fix: phase one (the ring search) only proves water is
	// reachable at all and is still bot-centred, so a bot far from any water still stops searching
	// at the same ring it always did — that is what keeps the far case cheap and unchanged. Phase
	// two then re-centres on the water tile found and hugs the shore, bounded to that water's own
	// <=7,5 throw box, so it costs nothing extra in the far case either. See the function's own
	// header in bot_zgraph.cpp for the full contract.
	//
	// Still SAME FLOOR ONLY per call — `from.z` never varies within one call. selectFishingSpot is
	// what retries this on neighbouring floors (botFishZBand-bounded, zGraphReady_-gated, and only
	// once the same-floor index has also come up empty), by calling this function again with a
	// z-shifted `from`.
	static constexpr int32_t FISH_LOCAL_RADIUS = 20;
	// Ceiling on materializing isSightClear probes for ONE selection. Shared by the live scan
	// (bot_zgraph.cpp) and the portal-anchored cross-floor phase (bot_supply.cpp), which
	// threads a single budget across all its candidates. Same idiom as Z_DOOR_BRIDGE_BUDGET.
	static constexpr int32_t FISH_LOS_PROBE_BUDGET = 500;
	bool findNearbyFishingSpot(const Position& from, int32_t maxRadius, FishingSpot& out) const;
	// Same search, sharing a caller-supplied LOS-probe budget instead of a fresh
	// FISH_LOS_PROBE_BUDGET per call. Exists for selectFishingSpot's portal-anchored cross-floor
	// phase, which probes up to FISH_PORTAL_CANDIDATES_MAX candidate portal landings in ONE
	// selection call — without a shared budget that would be N fresh budgets instead of one
	// ceiling. The 3-arg overload is unchanged: it just supplies its own fresh budget.
	bool findNearbyFishingSpot(const Position& from, int32_t maxRadius, FishingSpot& out,
	                           int32_t& losBudget) const;
	// Nearest eligible spot for this bot, honouring botFishMaxDist / botFishMaxDz / botFishZBand
	// and the shared isCrowded() check. False when the bot's town has none in reach. Tries same
	// floor before other floors, and the live scan before the prebuilt index, in that strict
	// priority order — see the function's own header in bot_supply.cpp.
	bool selectFishingSpot(const BotState& bot, FishingSpot& out) const;
	// Plan the next hop of a cross-z route from the bot's position toward target.
	// Returns false when the graph has no route (caller falls back to the legacy
	// greedy FC scan). On success `out` is the FIRST portal to traverse.
	// routeHops (#299): when given, the number of hops of the whole planned route (the first is `out`).
	bool zPlanNextHop(BotState& bot, const Position& target, ZPlannedHop& out, bool forceGraph = false,
		size_t* routeHops = nullptr);
	// Full-route variant used by the /cavebot zplan debug command.
	bool zPlanFullRoute(const Position& from, const Position& target, std::vector<botnav::ZRouteHop>& hops, bool forceGraph = false, uint32_t forGuid = 0);
	// `site` tags which failure path quarantined the portal (logged as [ZBLACKLIST] site=...), so a
	// spurious-blacklist source can be found from the journal alone.
	void zBlacklistPortal(const Position& portalPos, const char* site = "other");
	bool zPortalBlacklisted(const Position& portalPos);
	int64_t zPortalBlacklistStamp(const Position& portalPos);
	// dumpnav v2: collect exact portals inside a region (same classifier as the graph build).
	void collectNavPortalsInRegion(int32_t x1, int32_t y1, int32_t z1, int32_t x2, int32_t y2, int32_t z2, std::vector<botnav::NavPortal>& out);

	// ========================================================================
	// BOT_HOUSE_VISIT — awake bots visit bot-owned houses (bot_house.cpp)
	// ========================================================================
	//
	// An awake bot in a town walks to a bot-owned house there, opens the door, and idles at one
	// interior tile, optionally greeting a hireling, standing at a locker, or training at a dummy.
	//
	// SAME FLOOR ONLY, and that is a product decision rather than a limitation to be lifted later:
	// the idle tile, the locker and the dummy are all on the floor the bot walks in on. It also
	// keeps the feature clear of the cross-floor planner stall that holds botFishZBand at 0.
	//
	// The interior INDEX is harvested in bot_zgraph.cpp, riding buildZPortalGraph's whole-map sweep
	// and persisted in the same disk cache — the fishing-spot rule: whole-map-sweep code lives with
	// the sweep, whatever consumes it. Everything else (which house, which tile, claims, the run
	// itself) is feature policy and lives in bot_house.cpp.

	// One house's interior, bucketed by floor. Only the entry floor is ever read today, but the
	// harvest is floor-keyed anyway because the sweep visits every z regardless — filtering during
	// the harvest would cost the same and throw information away.
	struct HouseFloor {
		std::vector<Position> idleTiles;   // walkable, not FC/teleport, nothing on top
		std::vector<Position> dummyTiles;  // exercise dummies (ItemType::isDummy)
		std::vector<Position> lockerTiles; // depot/locker items (ItemType::isDepot)
	};
	struct HouseInterior {
		uint32_t townId = 0;
		Position entry;                                  // House::getEntryPosition()
		std::unordered_map<uint8_t, HouseFloor> floors;  // z -> contents
	};
	// houseId -> interior. Built by the sweep, persisted at ZCACHE_VERSION 10.
	std::unordered_map<uint32_t, HouseInterior> houseInteriors_;
	// Raw per-cell harvest handed from the sweep to buildHouseInteriorIndex, mirroring how
	// waterCells is handed to buildFishingSpotIndex.
	struct HouseCell {
		uint32_t houseId = 0;
		Position pos;
		bool walkable = false;
		bool dummy = false;
		bool locker = false;
	};
	void buildHouseInteriorIndex(const std::vector<HouseCell>& cells); // bot_zgraph.cpp

	// townId -> bot-owned house ids. Built from g_game().map.houses.getHouses() at loadHuntData
	// time — NOT a map sweep, so unlike the interior index this one lives in bot_house.cpp.
	std::unordered_map<uint32_t, std::vector<uint32_t>> botHousesByTown_;
	void buildBotHouseIndex();
	bool isBotOwnedHouse(uint32_t houseId) const;

	// What the bot decided to do inside, chosen when the POI is offered so the walk has a concrete
	// destination the planner can route to.
	// SHRINE is appended, never inserted: HouseMode is persisted nowhere, but it IS logged as an
	// integer by [HOUSE_VISIT_START], so renumbering would silently reinterpret old journal lines.
	enum class HouseMode : uint8_t { IDLE = 0, HIRELING = 1, DUMMY = 2, LOCKER = 3, SHRINE = 4, BED = 5 };
	enum class HousePhase : uint8_t { APPROACH = 0, IDLE = 1 };
	struct HouseRun {
		uint32_t houseId = 0;
		HouseMode mode = HouseMode::IDLE;
		HousePhase phase = HousePhase::APPROACH;
		Position tile;             // the exact tile to stand on
		Position feature;          // dummy/locker/hireling position (mode != IDLE)
		std::string hirelingName;  // mode == HIRELING
		uint16_t trainWeaponId = 0;
		bool trainingActive = false;
		int64_t until = 0;         // when the idle window ends
		// Deadline for closing the last tiles onto `tile` once inside, mirroring FishingRun's
		// approachUntil. Armed the first tick the bot stands on a tile of this house, NOT at walk
		// start — the walk in is bounded by the planner's own 240s stale-target budget.
		int64_t settleUntil = 0;
		// #492: the run "arrived" without a body (a hibernated reroll, a boot placement, or an
		// approach carried into hibernation). Its mode is kept as INTENT -- hibernateHouseVisit
		// does not downgrade it -- and a wake applies it to the body (applyHouseBodyActivity).
		bool virtualBorn = false;
	};
	std::unordered_map<uint32_t, HouseRun> s_houseRuns; // guid -> run
	bool isHouseVisiting(uint32_t guid) const { return s_houseRuns.count(guid) != 0; }
	// True once the bot is physically inside the house it claimed — the gate for arming the settle
	// deadline, for the displacement guard, and for the exact-tile arrival test.
	bool isInsideRunHouse(const BotState& bot) const;

	// ---- #102 realism (batch 7), bot_realism.cpp + bot_house.cpp ----
	// #27 bed sleep. A bot in bedSleepers_ lies in that bed: awake for a moment while the stock
	// BedItem::sleep walk event puts it on the bed, then hibernated (tickRealismTimers) and frozen
	// -- virtualTick skips it and wakeBot refuses it -- until untilMs, when it wakes ON the bed.
	struct BedSleep {
		Position bedPos;
		uint32_t houseId = 0;
		int64_t sinceMs = 0;
		int64_t untilMs = 0;
		int64_t retryMs = 0;
	};
	std::unordered_map<uint32_t, BedSleep> bedSleepers_;
	bool bedWakeForce_ = false;  // set around the engine's own timed/forced wake of a sleeper
	int64_t nextBedTickMs_ = 0;
	std::vector<std::pair<Position, Position>> houseBedSpots(const std::vector<Position>& idleTiles,
		uint32_t houseId, uint32_t guid) const;
	bool startBedSleep(BotState& bot, const Position& bedPos, uint32_t houseId, const char* why);
	bool bedSleepRefusesWake(const BotState& bot) const;
	bool bedWakePlacement(const BotState& bot, Position& placeAt) const;
	void finishBedWake(BotState& bot, const std::shared_ptr<Player>& player, const char* path);
	std::string bedSleepStatus(const BotState& bot) const;
	// bed logout (bot_realism.cpp + bot_house.cpp + doTimeOfDayPopulation). A bot the
	// time-of-day curve logs out may end asleep in a free bed of a bot-owned house within
	// BED_LOGOUT_MAX_DIST (botPopulationBedLogoutPct). Live: it walks there as a BED house visit
	// (bedLogouts_ holds it until tickRealismTimers hibernates it on the bed, then deactivates it);
	// virtual: the bed state is written for a hibernated bot nobody can see (virtualBedLogout).
	static constexpr int32_t BED_LOGOUT_MAX_DIST = 30;
	static constexpr int64_t BED_LOGOUT_WALK_MS = 120000;
	static constexpr int64_t BED_DECISION_TTL_MS = 600000;
	static constexpr int32_t BED_LOGOUT_SCANS_PER_PASS = 4;
	struct BedLogout {
		Position bed;
		Position stand;
		uint32_t houseId = 0;
		int64_t sinceMs = 0;
		int32_t dist = 0;
		bool seenStart = false;
		bool forced = false;   // `/cavebot <bot> bedlogout`: exempt from the surplus / curve_off cancels
	};
	std::unordered_map<uint32_t, BedLogout> bedLogouts_;
	enum class BedDecisionKind : uint8_t { HIT, MISS, NO_BED, SEEN, ABORT };
	struct BedDecision {
		BedDecisionKind kind = BedDecisionKind::NO_BED;
		int32_t hour = -1;
		int64_t untilMs = 0;
	};
	std::unordered_map<uint32_t, BedDecision> bedDecision_; // sticky per curve hour, <= 10 min
	struct BedLogoutSpot {
		Position stand;
		Position bed;
		uint32_t houseId = 0;
		int32_t dist = 0;
	};
	struct BedLogoutStats {
		uint64_t live = 0, virt = 0, napping = 0, rolledHit = 0, rolledMiss = 0, noBed = 0, seenVirtual = 0;
		uint64_t refused = 0, walkStarts = 0, walkAborts = 0, liveSeen = 0, castSeen = 0, bedWakes = 0;
		uint64_t stateBad = 0, scans = 0, scanUsSum = 0, deferred = 0;
		uint32_t scanUsMax = 0;
	} bedLogoutStats_;
	int64_t nextBedLogoutTickMs_ = 0;
	std::string bedLogoutDisabledLogged_;
	int32_t popCurHour_ = -1;     // the curve hour of the last population pass (sticky decisions)
	int32_t popCurTarget_ = -1;   // its target (surplus cancel in tickBedLogouts)
	bool bedLogoutHouseAllowed(uint32_t houseId) const;
	const char* bedLogoutDisabledWhy() const;
	const char* bedLogoutHeldBy(const BotState& bot) const;
	bool canDeactivateNow(const BotState& bot) const;
	const std::vector<Position>& housePillowTiles(uint32_t houseId) const;
	bool findBedLogoutSpot(const BotState& bot, bool live, BedLogoutSpot& out);
	bool startLiveBedLogout(BotState& bot, const BedLogoutSpot& spot, bool forced);
	bool virtualBedLogout(BotState& bot, const BedLogoutSpot& spot, const char* why);
	void completeLiveBedLogout(BotState& bot, const char* why);
	void abortBedLogout(uint32_t guid, const char* reason, bool fallback);
	void tickBedLogouts(int64_t now);
	std::string bedLogoutStatus() const;
	std::string bedLogoutCounters() const;
	std::string forceBedLogout(BotState& bot);
	std::string forceBedWake(BotState& bot);
	// #104 disguised rescues. rescueTeleport() is the one gate the rescue sites use (via
	// BOT_RESCUE_TELEPORT); a deferred one lives in pendingRescues_ and owns the bot's tick
	// (tickPendingRescue) until it can jump unseen, or the deadline passes.
	struct PendingRescue {
		Position dest;
		bool push = true;
		const char* site = "";
		int64_t startMs = 0;
		int64_t deadlineMs = 0;
		int64_t nextWalkMs = 0;
		int32_t walks = 0;
		// #251: off-screen staging retry backoff. While the bot is unwatched but its landing is
		// watched, chooseAssemblyStagingPos (up to 24 A* path checks + ~10 [TPSAFE] warnings) used to
		// run EVERY tick until the deadline: 8,770 warnings in 90 s for one bot. The cheap "is the
		// landing still watched" test still runs every tick, so the jump fires the moment the
		// watcher leaves; only the staging search backs off (RESCUE_STAGE_RETRY_*).
		int64_t nextStageTryMs = 0;
		int32_t stageTries = 0;
	};
	std::unordered_map<uint32_t, PendingRescue> pendingRescues_;
	struct RescueStats {
		uint64_t direct = 0, offscreen = 0, deferred = 0, hidden = 0, fallback = 0, dropped = 0;
	} rescueStats_;
	ReturnValue rescueTeleport(BotState& bot, const std::shared_ptr<Player>& player, const Position& dest,
		bool push, const char* site);
	void executePendingRescue(BotState& bot, const std::shared_ptr<Player>& player, Position landing,
		const char* how);
	bool tickPendingRescue(BotState& bot);
	bool rescueWatched(const Position& p, const Position& self, bool selfIsCamera) const;
	void flushPendingRescue(BotState& bot, const char* why);
	void dropPendingRescue(uint32_t guid, const char* why);
	void tickRealismTimers();
	std::string realismStatus() const;

	// Claims. Separate from s_approachReservations on purpose: that table is released by
	// clearPlannerWalk, which fires on ordinary POI arrival — exactly when a house visitor still
	// needs its tile held. All three are read-filtered on expiresAt, so an exit path that misses
	// endHouseVisit costs a TTL rather than a permanently consumed slot.
	struct HouseClaim {
		uint32_t guid = 0;
		int64_t expiresAt = 0;
	};
	// Walk in (up to the 240s planner budget) + botHouseIdleMaxSec (600s) + slack.
	static constexpr int64_t HOUSE_CLAIM_MS = 900000;
	std::unordered_map<uint64_t, HouseClaim> s_houseTileClaims;  // botTileKey(tile|dummy) -> claim
	std::unordered_map<uint32_t, std::vector<HouseClaim>> s_houseOccupants; // houseId -> visitors
	bool isHouseTileClaimed(const Position& tile, uint32_t byGuid) const;
	uint32_t houseOccupantCount(uint32_t houseId, uint32_t excludeGuid) const;
	void releaseHouseClaims(uint32_t guid);

	// Offer/arrival/lifecycle. Mirrors the fishing run's shape one-for-one.
	bool pickHouseVisit(const BotState& bot, HouseRun& out) const; // candidate for the POI roll
	// Commit the claims a pick chose. Split from pickHouseVisit so a candidate can be OFFERED to
	// the weighted roll without reserving anything — a candidate that loses must leave nothing
	// behind, which is the discipline the NPC-visit slot already follows.
	void claimHouseVisit(uint32_t guid, const HouseRun& run);
	// Arrival, for BOTH entry points: a POI-driven visit (currentPOI set) and a forced
	// `/cavebot house` (currentPOI null). Returns true when it consumed the tick. Gated on the run
	// rather than on currentPOI precisely because the two differ there, and the 3-tile generic
	// arrival would otherwise eat the forced one while the bot was still outside the building.
	bool tryHouseArrival(BotState& bot);
	void startHouseVisit(BotState& bot);      // called by tryHouseArrival once standing on the tile
	bool tickHouseVisit(BotState& bot);       // true = consumed the tick
	void endHouseVisit(uint32_t guid, const char* reason);
	void stopHouseTrainingIfActive(BotState& bot);
	// ---- Visits survive hibernation (2026-11-23) ----
	// A house or shrine visit in progress is NOT cancelled when the bot hibernates (88 of 117
	// house visits and 16 of 36 shrine visits used to die that way, median walk 53 tiles). The
	// virtual twin carries it instead: an APPROACH run "arrives" at once (currentPos = the claimed
	// tile, DWELLING for the rolled idle window, claims held), an IDLE run keeps dwelling, and
	// virtualTickVisitRuns ends both when the dwell runs out. A wake inside the window places the
	// bot ON the tile (wakeBot reads currentPos), where the live tick*Visit resumes it; a wake that
	// lands elsewhere ends it as "displaced". Sub-activities that need a body (dummy training,
	// bed, hireling greeting) degrade to plain idle. Called from hibernateBot while the Player
	// still exists. Returns true if a run was carried over.
	bool hibernateHouseVisit(BotState& bot);
	// ---- #492 virtual house visits (bot_house.cpp) ----
	// A hibernated bot that wins the house POI (or a boot warm start that rolls a house) arrives at
	// once: currentPos = run.tile, DWELLING for the idle window, claims held to until + 60 s, mode
	// kept as intent. `remainingPct` < 100 = already part-way through (boot). False = no run.
	bool virtualHouseArrive(BotState& bot, const char* why, int32_t remainingPct = 100);
	// The body half of a virtual-born run, on a wake or at boot: DUMMY -> exercise training, BED ->
	// startBedSleep, HIRELING/SHRINE -> face the feature, IDLE/LOCKER -> nothing. Returns the
	// [VHOUSE] action (train|bed|face|idle) or nullptr when the bot has no virtual-born IDLE run.
	const char* applyHouseBodyActivity(BotState& bot, const std::shared_ptr<Player>& player, const char* why);
	// The dummy kickoff shared by startHouseVisit and applyHouseBodyActivity. True = training.
	bool houseStartTraining(BotState& bot, const std::shared_ptr<Player>& player, HouseRun& run);
	// Extend this bot's tile + occupancy claims to at least holdUntil.
	void holdHouseClaims(uint32_t guid, uint32_t houseId, int64_t holdUntil);
	// #482 + #492: a boot warm start into a house of the bot's town (bot_engine.cpp bootWarmStart).
	bool bootWarmHouse(BotState& bot, const std::shared_ptr<Player>& player);
	static const char* houseModeName(HouseMode m);
	bool isVirtualHouseRun(uint32_t guid) const {
		const auto it = s_houseRuns.find(guid);
		return it != s_houseRuns.end() && it->second.virtualBorn && it->second.phase == HousePhase::IDLE;
	}
	// [VHOUSE] 5-min window (logged + reset with [VISIT_STATS]).
	struct VHouseStats {
		uint32_t starts = 0, bootStarts = 0, wakes = 0, beds = 0, trains = 0, faces = 0, held = 0, ends = 0;
		std::unordered_set<uint32_t> towns;
	} vhouse5m_;
	bool hibernateShrineVisit(BotState& bot);
	void virtualTickVisitRuns(BotState& bot);
	// Cumulative since engine load, logged with the 5-min States line as [VISIT_STATS].
	// "cancelled" = ended before arrival (any reason); "virtual" = arrivals made by the twin.
	struct VisitStats {
		uint64_t houseStarted = 0, houseArrived = 0, houseArrivedVirtual = 0, houseCancelled = 0;
		uint64_t shrineStarted = 0, shrineArrived = 0, shrineArrivedVirtual = 0, shrineCancelled = 0;
		uint64_t houseCarried = 0, shrineCarried = 0; // hibernations a run survived
	} visitStats_;
	// One-shot: set by endHouseVisit, consumed by the next doActivityReroll whatever it rolls, so
	// the walk OUT of the house gets the scoped planner (door handling) exactly once.
	std::unordered_set<uint32_t> s_houseExitPlanner;
	// /cavebot house [<houseId>] — force a visit now, bypassing botHouseVisitPct.
	std::string forceHouseVisit(BotState& bot, const std::string& arg);
	// /cavebot houseinfo [<houseId>|near] — dump the cached interior + door ids.
	std::string describeHouseInterior(const BotState& bot, const std::string& arg) const;

	// ---- BOT_SHRINE_IDLE (bot_shrine.cpp) ----
	//
	// Shape is the house visit's, not the fishing run's, and that is deliberate. A shrine visit
	// reserves ONE exact tile so the bot can face the furniture; fishing tolerates the generic
	// 3-tile POI arrival only because it re-scans live water and carries an approach grace, and
	// neither of those exists here. So: run created at offer time in APPROACH, an early arrival
	// hook in doIdle gated on the run rather than on currentPOI (a forced visit has no POI), an
	// exact-tile test, and a settle deadline.
	enum class ShrinePhase : uint8_t { APPROACH = 0, IDLE = 1 };
	struct ShrineRun {
		Position shrine;                              // blocking furniture — what we face
		Position stand;                               // the reserved cardinal-adjacent tile
		uint8_t  kind = 0;                            // SHRINE_KIND_REWARD / _IMBUING
		ShrinePhase phase = ShrinePhase::APPROACH;
		int64_t  settleUntil = 0;                     // armed on first contact, like HouseRun's
		int64_t  until = 0;                           // idle window end
		int64_t  nextGlanceMs = 0;                    // next cosmetic re-face
		uint8_t  reseats = 0;                         // walk-backs onto the stand after a wake (max 2)
	};
	std::unordered_map<uint32_t, ShrineRun> s_shrineRuns;
	bool isShrineVisiting(uint32_t guid) const { return s_shrineRuns.count(guid) != 0; }

	// Walk in (up to the 240s planner budget) + botShrineSettleSec (45s) + botShrineIdleMaxSec
	// (240s) = 525s, plus slack. Same one-number-for-the-whole-trip discipline as FISH_CLAIM_MS
	// (960s) and HOUSE_CLAIM_MS (900s); below ~530s the claim would lapse mid-dwell.
	static constexpr int64_t SHRINE_CLAIM_MS = 600000;
	// botTileKey(stand tile) -> claim. Keyed by (guid, kind) in the VALUE, not just guid: a single
	// reroll offers both kinds and therefore takes two claims, so a guid-only release fired when
	// one kind loses the roll would free the winning kind's claim too.
	struct ShrineClaim {
		uint32_t guid = 0;
		uint8_t  kind = 0;
		int64_t  expiresAt = 0;
	};
	std::unordered_map<uint64_t, ShrineClaim> s_shrineTileClaims;
	bool isShrineTileClaimed(const Position& tile, uint32_t byGuid) const;
	uint32_t shrineOccupantCount(const Position& shrine, uint32_t excludeGuid) const;
	void claimShrineSpot(uint32_t guid, uint8_t kind, const ShrineSpot& spot);
	void releaseShrineClaim(uint32_t guid, uint8_t kind);   // one kind
	void releaseShrineClaims(uint32_t guid);                // every kind, for teardown

	// The scan itself. One pass collects BOTH kinds — never call it per kind.
	bool findNearbyShrines(const Position& from, int32_t radius, ShrineScanResult& out) const;
	// Memo-backed lookup for a town; fills s_shrineMemo on first use (both anchors, both kinds).
	const ShrineMemo& shrineMemoForTown(uint32_t townId);
	// P1 of the two-tier lookup: ONE bot-centred live scan, run once per reroll and shared by both
	// kinds. findNearbyShrines already fills both kinds in a single pass, so calling it per kind
	// would double the cost for nothing. Mirrors the fishing ladder (bot_supply.cpp): local live
	// scan first, prebuilt lookup only as a fallback.
	void findLocalShrines(const BotState& bot, ShrineScanResult& out) const;
	// Candidate for the POI roll. Commits nothing — claiming is the caller's job, so a candidate
	// that loses the weighted roll leaves nothing behind. `local` is P1's result for this reroll.
	bool selectShrineSpot(const BotState& bot, uint8_t kind, const ShrineScanResult& local,
	                      ShrineSpot& out);

	bool tryShrineArrival(BotState& bot);
	void startShrineVisit(BotState& bot);
	bool tickShrineVisit(BotState& bot);
	void endShrineVisit(uint32_t guid, const char* reason);
	// /cavebot <bot> shrine [reward|imbuing] — force a visit now, bypassing botShrineVisitPct.
	std::string forceShrineVisit(BotState& bot, const std::string& arg);
	// /cavebot shrines [<town>] — force-fill every town's memo and dump it.
	std::string describeShrines(const std::string& arg);

	// ---- Seasonal event strategies (bot_event.cpp, kernel bot_eventcore.hpp) ----
	// A run is one bot's trip to one event: TRAVEL -> APPROACH -> PERFORM -> LEAVE. While it exists
	// the bot is busy to every other subsystem (party, guild assist, roam, trade wake, reroll).
	struct EventRun {
		botevent::EventId ev = botevent::EventId::NONE;
		botevent::Phase phase = botevent::Phase::TRAVEL;
		botevent::LegTries tries;
		botevent::LegTries leaveTries;
		botevent::Leg leg = botevent::Leg::STUCK; // the leg in flight (STUCK = none)
		uint32_t legScript = 0; // the authored leg running (SCRIPT leg)
		std::string lastAct; // last strategy action (telemetry on change)
		int32_t stage = 0; // event stage the site was chosen for (cake 1 / 2)
		uint8_t site = 0; // index into the event's site list
		bool virt = false; // carried by the hibernated twin
		int64_t joinedMs = 0, arrivedMs = 0, performUntilMs = 0, searchUntilMs = 0;
		int64_t virtArriveMs = 0, nextActMs = 0, legStartMs = 0, nextWalkMs = 0;
		int64_t stayHoldMs = 0; // #31 stay-until-done: when the event first read as over while work was left (0 = not holding)
		Position walkGoal {};
		uint32_t targetId = 0;
		bool engaged = false;
		int32_t bites = 0, biteTries = 0, kills = 0, looted = 0, delivered = 0;
		Position cakePos {}; // the edible tile being eaten
		Position corpsePos {}; // last golem kill (stage 1 loot)
		int64_t corpseUntilMs = 0;
		uint8_t talkStep = 0; // stage 1 baker dialog
		int64_t talkAtMs = 0;
		int32_t heldBeforeTalk = 0;
		uint8_t patrolIdx = 0;
		uint32_t lastTargetHp = 0;
		int64_t dmgDealt = 0;
		// cake stage 3, Brutus' mark errand (#30). site 0..4 = that city's extraction machine, 5 = the isle.
		uint8_t markVisitedPrev = 0; // the errand as last read (steps are counted when the core's state moves)
		bool markArmedPrev = false, markKnown = false, markDirty = true;
		bool markHelpTried = false, markTalkReward = false;
		int32_t markSteps = 0, markStepTries = 0, markTalkTries = 0, markStepOff = 0;
		int64_t markLegMs = 0, markStepMs = 0, markReadMs = 0, markBusyMs = 0;
		Position markTile {}; // the tile being stepped on
		std::vector<std::string> markLines; // the Brutus dialog in progress (talkStep indexes it)
		// The Lightbearer (#52): site 0 = Lucius, 1..3 a basin (bot_event.cpp kLbSite). talkStep = the Lucius dialog.
		uint16_t lbMaskPrev = 0, lbSkip = 0; // lit basins as last read from the core; basins given up this run
		bool lbTorchPrev = false, lbKnown = false, lbDirty = true;
		int32_t lbLit = 0, lbTries = 0, lbReachTries = 0, lbTalkTries = 0;
		int64_t lbLegMs = 0, lbTileMs = 0, lbUseMs = 0, lbBusyMs = 0, lbTalkMs = 0;
		Position lbTile {}; // the tile next to the basin the bot walks to
		// Christmas (#59). Grynch raid: site = the raid city (bot_event.cpp kGrynch); the goblin the bot walks
		// to (SEARCH) and since when, the goblin it fights and since when, goblins given up this run, the
		// last walk-leg cut check, and whether it arrived live while the city was raided (the engaged% row).
		uint32_t gyGoalId = 0, gyTargetId = 0;
		int64_t gyGoalMs = 0, gyTargetMs = 0, gyCutMs = 0;
		std::vector<uint32_t> gySkip;
		bool gyArrivedLive = false;
		int32_t gyGiveups = 0;
		// Santa visit: site = the Santa city (kSanta); the claim as last read, the dialog tries, timers.
		bool santaPrev = false, santaKnown = false, santaDirty = true;
		int32_t santaTalkTries = 0;
		int64_t santaLegMs = 0, santaAbsentMs = 0;
		// crystal #75: a WALK leg's no-progress watch (where the bot stood when the watch last moved, since when,
		// and the last tick the watch ran, so a fight in between does not count as standing still).
		Position moveRefPos {};
		int64_t moveRefMs = 0, moveCheckMs = 0;
		bool houseEscaped = false; // the leg already said `alana sio` once this run
		// crystal #88: the Fury Dungeon's floor-change step (hole on z13 / stairs on z14): failed tries since the
		// last good step, and since when the walk to the tile beside it has run.
		uint8_t fcTries = 0;
		int64_t fcWalkMs = 0;
		// crystal #52 re-run: a TOWN leg waits out the bot's PZ lock (doTravel drops a pz-locked journey on its
		// first tick) since pzWaitMs; a WALK leg near a crowded stand re-aims at a free tile, or waits
		// (crowdWaits, free of the walk tries) while every tile in the arrival radius is taken.
		int64_t pzWaitMs = 0;
		uint8_t crowdWaits = 0;
		// crystal #52 round 3: the PZ walk-off goes to a quiet non-PZ refuge near the bot (pzRefuge, picked
		// pzRefugePicks times this wait), not to the home temple; a WALK leg that the planner gave up on at
		// once (walkFastFails; walkFromPos = where the leg started) goes through the site's via checkpoints
		// (viaIdx = the checkpoint of the leg in flight, -1 = the stand; viaMask = checkpoints already used).
		Position pzRefuge {};
		uint8_t pzRefugePicks = 0;
		int64_t pzWaitFirstMs = 0; // when this wait began: the hold restarts on each fight, never past PZ_WAIT_MAX_MS from here
		Position walkFromPos {};
		uint8_t walkFastFails = 0;
		uint8_t viaMask = 0;
		int8_t viaIdx = -1;
		// Orcsoberfest (#85) / Rise of Devovorga (#68), bot_event.cpp eventOdPerform. site = the schnitzel town,
		// the incarnation (devo::INC index) or the reward room's entry portal.
		int32_t odPoints = -1; // Schnitzel Points as last read from the player KV (-1 = not read yet)
		int64_t odReadMs = 0, odFoodSinceMs = 0, odStepMs = 0, odItemMs = 0, odSeenMs = 0;
		int32_t odGrinds = 0, odPicks = 0, odFeeds = 0, odEnters = 0, odChestTries = 0, odStepFails = 0, odUseFails = 0;
		Position odItemPos {}; // the grinder / food item being fetched
		bool odEligible = false, odClaimed = false;
		// #68 routes: the reward rooms' five chests (devo::CHEST): uses per chest, the claimed ones (player KV, bit i),
		// the chest being walked to and since when, the room crossings that failed in a row.
		int32_t odChestTry[5] = {};
		uint32_t odChestMask = 0;
		int8_t odChest = -1;
		int64_t odChestSinceMs = 0;
		int32_t odCrossFails = 0;
		uint8_t odLeaveArea = 0; // the area the LEAVE phase last saw (a new area starts its own exit tries)
		bool odNoRoom = false; // a pickup failed for room or capacity: the run stops picking up (a full backpack, debug run: 400 tries)
		// Last Creep Standing (#68), bot_event.cpp eventLcsPerform: Casper's dialog (lines, next line, dialogs
		// started), the round (seen on the stage, reached the reward room), the side room last seen (-1 = none: a new
		// room = a teleporter taken), the cycle's wand and step timers, the carpet tile it waits on.
		std::vector<std::string> lcsTalk;
		uint8_t lcsTalkIdx = 0, lcsTalkTries = 0;
		int64_t lcsWandMs = 0, lcsStepMs = 0, lcsAbsentMs = 0, lcsWalkMs = 0;
		bool lcsRoundSeen = false, lcsWon = false, lcsDeadlineSet = false;
		int8_t lcsRoomPrev = -1;
		int32_t lcsGates = 0, lcsWands = 0, lcsGateFails = 0;
		Position lcsSpot {};
		int64_t lcsReactMs = 0; // a cycle's wand waits for this (a player's reaction after the teleport onto the white floor)
		int64_t lcsRoundTs = 0; // the round (unix s) the run waits for: the earliest nextTs seen before the stage
		// The stages #121 skipped (bot_event.cpp eventOdPerform): the island's minigames, King Chuck's feast, the
		// Devovorga girl and stage-3 lair. odGame = botevent::orcsgames::Game played or headed to (255 = none picked).
		uint8_t odGame = 255, odGameStep = 0;
		std::array<uint8_t, 5> odGameTries {};
		bool odGamesDone = false, odGreeted = false;
		int64_t odGameMs = 0, odWaitMs = 0, odUseMs = 0, odFestive0 = 0, odGameFestive = 0, odRoundMs = 0;
		int32_t odNails = 0, odHits = 0, odCasts = 0, odEats = 0, odFeasts = 0, odYields = 0, odGames = 0, odHammerRound = -1, odWakesSeen = -1;
		std::vector<int64_t> odSipMs; // Hammerschlagen: this bot's sips (3 within 20 s = Superdrunk, orcsoberfest_hammer.lua)
		Position odLanePos {}; // the cask / beam / rod in use (claimed in s_od.claims)
		// King Chuck's feast, the chasers' stages: the trap this bot works with, the last kite step, the feast's own hit
		// counter as this bot saw it (journal `feast kite`)
		Position odTrap {};
		int64_t odKiteLogMs = 0;
		int64_t odLastDecMs = 0; // #feast-wins: last feast decision in a round (gap telemetry)
		uint32_t odHerdId = 0; // #feast-wins: the herded beer and its best casks-field value (stuck = no progress 3 s)
		int32_t odHerdBest = INT32_MAX;
		Position odHerdBeer {}; // the captured beer being herded, since when it stands, the herd spots it ignored
		int64_t odHerdMs = 0;
		std::vector<Position> odHerdBad;
		int32_t odKiteSteps = 0, odLures = 0;
		// calendar events (bot_event.cpp "Calendar events"): the job (nest / piñata spot / vat tile, -1 = none), where
		// and since when, its tries; jobs done and given up this run; the NPC dialog (lines, next line, dialogs started);
		// jobs skipped this run (nest index, spot, a refused target's guid); the haul / the bought tool handed out; the
		// player KV to read again; the way out started (Gruffy); the colour call made; the infant state last seen and the
		// wish / ingredient last seen.
		int32_t calIdx = -1, calTries = 0, calJobs = 0, calFails = 0, calTalkTries = 0, calPrev = 0;
		Position calPos {};
		int64_t calSinceMs = 0, calWalkMs = 0;
		std::vector<std::string> calTalk;
		uint8_t calTalkIdx = 0, calStep = 0;
		std::vector<int32_t> calSkip;
		bool calHauled = false, calDirty = true, calLeft = false, calTool = false, calSaid = false;
		// Demon's Lullaby: the "where it stands" site (run.site DL_SITE_HERE, a wish done on the spot); a kiss helper's
		// infant put down (where, when, for whom); the wish site search started (ms).
		botevent::Site calHere {};
		Position calDropPos {};
		std::weak_ptr<Item> calDropItem; // the infant a Lullaby kiss helper put down
		int64_t calDropMs = 0, calSearchMs = 0;
		uint32_t calHelpFor = 0;
		// crowd wait (eventCrowdStep): since when the bot waits for a creature it may not pass on the way to its spot,
		// the tile it waits on (beside the way, never in a 1-wide passage), the blocker, the next probe, the last move (a
		// stall starts the probe), the wait this job has had, and the job's bounded wait spent.
		int64_t crowdSinceMs = 0, crowdProbeMs = 0, crowdMovedMs = 0, crowdJobWaitMs = 0, crowdWalkMs = 0;
		Position crowdAt {}, crowdLastPos {};
		uint32_t crowdBlocker = 0;
		bool crowdTimedOut = false;
		// crowd push (eventCrowdPush): the blocker the roll was made for and its result, the pushes tried on him this
		// job, the drag in flight (sent at, from, to, a real player?), and the walk up to him (until when).
		uint32_t crowdPushTarget = 0, crowdPushTargetGuid = 0;
		bool crowdPushHit = false, crowdPushReal = false;
		bool crowdPushNpc = false, crowdPushTalkNoted = false; // the blocker is an NPC; its "talking" line was logged
		uint8_t crowdPushTries = 0;
		int64_t crowdPushMs = 0, crowdPushApproachMs = 0;
		Position crowdPushFrom {}, crowdPushTo {};
		struct CrowdPushSeen {
			uint32_t id = 0;
			bool hit = false;
			uint8_t tries = 0;
		};
		std::vector<CrowdPushSeen> crowdPushSeen; // this job's blockers: the roll and the tries kept, so a bot that sees
		                                          // two blockers in turn never rolls twice for the same one
	};
	// what eventCrowdStep tells the event's walk: GO on walking, HOLD (waiting beside the way this tick), REPICK
	// (blocked: take another free spot), TIMEOUT (the bounded wait is spent: give the spot up as `blocked`).
	enum class CrowdStep : uint8_t { GO, HOLD, REPICK, TIMEOUT };
	std::unordered_map<uint32_t, EventRun> eventRuns_;
	// crystal #73: an awake bot on an event run killed its attacker through IDLE_DEFEND; the run resumes
	// instead of the idle stranded recovery (bot_stranded.cpp -> bot_event.cpp, `[EVENT] defend-resume`).
	void noteEventDefendResume(BotState& bot);
	// crystal #52 round 3: an awake bot on an event run does not cast a PZ-locking rune at a monster (it
	// still may at a player): the run's next town leg cannot start while the caster is PZ-locked.
	bool eventHoldsPzRune(const BotState& bot, uint16_t runeId);
	// crystal #88: the Fury Dungeon's one floor change as an explicit step (bot_event.cpp). down = the hole
	// on z13 (approach / patrol), else the stairs up on z14 (leave). False = not applicable or out of tries.
	bool eventFuryFloorStep(BotState& bot, EventRun& run, bool down);
	// crystal #75: a bot boxed in inside a house (player furniture round the door) leaves the way any
	// character can: `alana sio "<own name>"` (House: "Everyone can cast this on themselves").
	bool escapeHouseBySpell(BotState& bot, const char* why);
	// house exit guard (bot_house.cpp): a bot stands only in a bot-owned house and only where a walk
	// out starts. Hibernated -> moved to the house exit before a wake places it (houseExitOnWake); awake ->
	// `alana sio` (engine teleport if refused) while nobody sees it, else held (houseExitGuard).
	// `[HOUSE_EXIT] bot= house= reason=boxed|foreign|wedged how=spell|teleport|wake_entry|held|failed why=` + 60s line.
	static constexpr uint8_t HOUSE_EXIT_OK = 0, HOUSE_EXIT_BOXED = 1, HOUSE_EXIT_FOREIGN = 2, HOUSE_EXIT_WEDGED = 3;
	static constexpr int64_t HOUSE_EXIT_CHECK_MS = 5000;
	struct HouseExitStats {
		uint32_t boxed = 0, foreign = 0, wedged = 0, spell = 0, teleport = 0, wakeEntry = 0, held = 0, failed = 0;
		uint32_t exitLegs = 0; // planner legs redirected to the house exit (houseExitLegTarget)
	};
	static constexpr int64_t HOUSE_EXIT_STILL_MS = 45000;
	struct HouseExitStill {
		Position at;
		int64_t since = 0;
	};
	std::unordered_map<uint32_t, HouseExitStill> houseExitStill_;
	std::unordered_map<uint32_t, Position> s_houseExitLegLast; // last exit a planner leg was redirected to (log once)
	Position houseExitLegTarget(const BotState& bot, const Position& target) const;
	HouseExitStats houseExit60s_;
	uint64_t houseExitTotal_ = 0;
	std::unordered_map<uint32_t, int64_t> houseExitNextCheck_;
	std::unordered_map<uint32_t, int64_t> houseExitHeldLogNext_;
	uint8_t houseExitVerdict(const Position& p, uint32_t& outHouseId) const;
	static const char* houseExitReasonName(uint8_t verdict);
	void noteHouseExit(const BotState& bot, uint32_t houseId, uint8_t verdict, const char* how, const char* why,
		const Position& from, const Position& to);
	void houseExitOnWake(BotState& bot);
	void houseExitGuard(BotState& bot, const char* why, bool force, bool wedged = false);
	std::string houseExitSummary60s();
	std::string describeHouseExit(const BotState& bot, const std::string& arg) const;
	bool isEventRunning(uint32_t guid) const { return eventRuns_.count(guid) != 0; }
	// Boss raids (bot_boss.cpp): about 38 bots do warzones 1-3 as one group once a day.
	friend struct RaidOps;
	bool isRaidMember(uint32_t guid) const; // called for the raid, from the call until it is on its way home
	bool isRaidInside(uint32_t guid) const; // from the Gnomebase on: the raid owns its tick
	// A run drives this bot (a seasonal event or a boss raid): no reroll, no errand, no recruiting.
	bool ownedByRun(uint32_t guid) const { return isEventRunning(guid) || isRaidMember(guid); }
	void raidTick(int64_t nowMs);
	bool tickRaid(BotState& bot, const std::shared_ptr<Player>& player); // true = it owned the tick
	bool virtualTickRaid(BotState& bot);
	bool raidRefusesHibernate(const BotState& bot, std::string_view path) const;
	void raidOnHibernate(BotState& bot);
	void raidNoteDeath(BotState& bot);
	std::string raidStatusText(uint32_t guid) const;
	std::string raidCommand(const std::string& arg);
	// The queued steps of a body (protected in Creature; this class is its friend, RaidOps is not).
	static bool raidWalks(const Player& body) { return !body.listWalkDir.empty(); }
	static void raidDropSteps(Player& body) {
		if (!body.listWalkDir.empty()) {
			body.listWalkDir.clear();
			body.stopEventWalk();
		}
	}
	// v3 (#31): a cake lurer with a golem on the hook never gives way to the bot-yield system (bot_event.cpp).
	bool eventHoldsPlace(uint32_t guid) const;
	bool eventLureBusy(uint32_t guid) const; // v4 (#31): a cake lurer has a golem on the hook (no counter side effect)
	bool isEventPerforming(uint32_t guid) const;
	// Next-task roll bin (doActivityReroll, live and virtual). True = the bot joined an event.
	// forceRoll 1..100 replaces the random join roll (the `event tryjoin` test hook); 0 = random.
	bool tryJoinEvent(BotState& bot, int32_t forceRoll = 0);
	bool startEventRun(BotState& bot, botevent::EventId ev, const char* why, bool force);
	// Live tick, before the state switch. True = it owned the tick.
	bool tickEventRun(BotState& bot, const std::shared_ptr<Player>& player);
	// Hibernated twin, before the virtual state switch. True = it owned the bot this pass.
	bool virtualTickEventRun(BotState& bot);
	void hibernateEventRun(BotState& bot);
	void endEventRun(BotState& bot, const char* reason, bool abort);
	void dropEventRun(uint32_t guid, const char* reason);
	// Per engine tick: world-state refresh (self-gated) + the 60 s [EVENT] summary.
	void eventTick(int64_t nowMs);
	// /cavebot event status|on|off|force <id> [min]|unforce|spawn pumpkin|sites
	std::string eventCommand(const std::string& arg);
	// #67 Nightmare Isles (bot_seasonhunt.cpp): hunts whose only way in is a Mini World Change portal.
	// Pick gate: true = this hunt goes through a portal that is not on the map now (WR_SEASON_CLOSED).
	bool seasonHuntClosed(const HuntScript& s);
	// Per engine tick: portal scan (10 s, self-gated) + the 60 s [MWC_HUNT] line.
	void seasonHuntTick(int64_t nowMs);
	// A hunt TELEPORT row ran: `before` = where the bot stood. Logs via=portal|bridge for a portal hunt.
	void seasonHuntNoteTeleportRow(const BotState& bot, const Position& before, const Position& row);
	// pickBotTown: true = keep the hunt's own town for this bot. A portal hunt's isle reaches no town on
	// foot (the way in and out is the MoveEvent), so the reach rule fell to the nearest temple (Roshamuul);
	// travel_from walks back to the hunt's town. Logs `[MWC_HUNT] town keep` once per bot and hunt.
	bool seasonHuntKeepsTown(const BotState& bot, uint32_t straight);
	// /cavebot seasonhunt [status]
	std::string seasonHuntCommand(const std::string& arg);
	// /cavebot <bot> event join <id>|leave|status
	std::string eventBotCommand(BotState& bot, const std::string& arg);
	// helpers (bot_event.cpp)
	bool eventActive(botevent::EventId ev, int32_t* stage = nullptr) const;
	const botevent::Site* eventSite(const EventRun& run) const;
	bool eventStartLeg(BotState& bot, EventRun& run, botevent::Leg leg, const botevent::Site& site, bool leaving);
	bool eventLegInFlight(BotState& bot, EventRun& run);
	// crystal #52 round 3: a WALK leg is over (arrived / dropped): note a via checkpoint reached or a fast fail.
	void eventWalkEnded(BotState& bot, EventRun& run, int64_t now);
	void eventWalkTo(BotState& bot, EventRun& run, const Position& goal);
	void eventArrive(BotState& bot, EventRun& run);
	bool eventPerform(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player);
	bool eventMarkPerform(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player); // cake stage 3 (#30)
	bool eventMarkExitIsle(BotState& bot, EventRun& run);
	bool eventLbPerform(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player); // The Lightbearer (#52)
	bool eventSantaPerform(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player); // Christmas, Santa (#59)
	// Orcsoberfest (#85) + Rise of Devovorga (#68): every stage strategy, the way out, the world adapter.
	bool eventOdPerform(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player);
	bool eventOdLeave(BotState& bot, EventRun& run);
	void eventOdWorldTick(int64_t nowMs);
	bool eventOdJoinGate(BotState& bot, botevent::EventId ev, const std::shared_ptr<Player>& player, botevent::JoinIn& in, int32_t forceRoll);
	bool eventOdStart(BotState& bot, EventRun& run, bool force);
	void eventOdEnd(BotState& bot, EventRun& run, const std::string& why, bool abort);
	std::string eventOdStatus() const;
	// Last Creep Standing (#68): the same set for Kurik's round (Nimmersatt and A Pirate's Death are disabled).
	bool eventLcsPerform(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player);
	bool eventLcsLeave(BotState& bot, EventRun& run);
	void eventLcsWorldTick(int64_t nowMs);
	bool eventLcsJoinGate(BotState& bot, const std::shared_ptr<Player>& player, botevent::JoinIn& in, int32_t forceRoll);
	void eventLcsEnd(BotState& bot, EventRun& run, const std::string& why, bool abort);
	std::string eventLcsStatus() const;
	// the calendar events: Spring into Life, Tibia Anniversary (piñatas, rags), Bewitched, Annual Autumn Vintage,
	// The Colours of Magic, Demon's Lullaby (bot_event.cpp "Calendar events").
	bool eventCalActive(botevent::EventId ev) const;
	void eventCalWorldTick(int64_t nowMs);
	const botevent::Site* eventCalSite(const EventRun& run) const;
	std::string eventCalWorldStr(botevent::EventId ev) const;
	std::string eventCalLoopStr(botevent::EventId ev) const;
	std::string eventCalStatus() const;
	bool eventCalJoinGate(BotState& bot, botevent::EventId ev, const std::shared_ptr<Player>& player, botevent::JoinIn& in, int32_t forceRoll);
	bool eventCalStart(BotState& bot, EventRun& run, bool force);
	bool eventCalPerform(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player);
	botevent::Act eventCalDecide(BotState& bot, EventRun& run, const botevent::Ctx& c, const char* detail);
	void eventCalSkip(BotState& bot, EventRun& run, const char* why);
	void eventCalLeave(BotState& bot, EventRun& run, const char* why);
	bool eventCalTalk(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, const std::shared_ptr<Npc>& npc);
	bool eventCalWalk(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, const Position& goal, int32_t dist);
	CrowdStep eventCrowdStep(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, const Position& goal, int32_t dist, const char* site,
	                         bool repick); //
	void eventCrowdEnd(BotState& bot, EventRun& run, const char* outcome); //
	// try to push the blocker of `pr` one tile aside (stock drag). GO = pushed, walk on; HOLD = a push or the walk up
	// to the blocker is in flight; NONE = no push (roll missed, not possible, capped): the caller waits as in.
	enum class CrowdPush : uint8_t { NONE, HOLD, GO };
	CrowdPush eventCrowdPush(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, const Position& goal, int32_t dist,
	                         const BotBlockProbe& pr, const char* site);
	CrowdPush eventCrowdPushResolve(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, const Position& goal, int32_t dist,
	                                const char* site);
	void crowdPushNote(const BotState& bot, const EventRun& run, const char* site, const std::shared_ptr<Creature>& target, bool ok, const char* why,
	                   bool force);
	void eventCrowdReset(EventRun& run); // a new job
	bool eventCalGiveUp(BotState& bot, EventRun& run, const Position& goal, int32_t dist, const char* why); // true = blocked, not unreachable
	Position crowdWaitTile(BotState& bot, const std::shared_ptr<Player>& player, const Position& goal, const BotBlockProbe& pr); //
	bool eventCalSpring(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, botevent::Ctx& c);
	bool eventCalPinata(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, botevent::Ctx& c);
	bool eventCalRags(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, botevent::Ctx& c);
	bool eventCalBewitched(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, botevent::Ctx& c);
	bool eventCalVintage(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, botevent::Ctx& c);
	bool eventCalColours(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, botevent::Ctx& c);
	bool eventCalLullaby(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, botevent::Ctx& c);
	bool eventCalLullabyStart(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player);
	bool eventCalLullabyNext(BotState& bot, const std::shared_ptr<Player>& player, const std::string& why);
	bool eventCalLeaveStep(BotState& bot, EventRun& run);
	void eventCalEnd(BotState& bot, EventRun& run, const std::string& why, bool abort);
	int32_t eventPickGrynchCity(const BotState& bot) const; // Christmas, the raided city (#59)
	bool eventRunActive(const EventRun& run) const; // the run's event (and, for the Grynch raid, its city) still on
	bool eventStayUntilDone(const BotState& bot, EventRun& run); // #31: a performing run holds on while the event's work is left
	bool eventPerformActive(const BotState& bot, EventRun& run); // eventRunActive, or held by stay-until-done
	bool eventLeaveStep(BotState& bot, EventRun& run);
	bool eventAttack(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& target);
	void eventStopAttack(BotState& bot, const std::shared_ptr<Player>& player);
	// A Piece of Cake stage 1 lure machine + city choice (bot_event.cpp).
	// needLureSlot: only cities whose lurers are below cake::lurerCap (the #10 surplus move).
	int32_t eventPickCakeCity(const BotState& bot, int32_t exclude, bool needLureSlot = false) const;
	// #10: an ambient bot (not performing a cake run) does not fight a Cake Golem during stage 1,
	// it walks off (tickIdleDefense): the golems are the lurers' and killers' supply.
	bool eventSparesMonster(const BotState& bot, const std::shared_ptr<Creature>& monster) const;
	bool eventSwitchCity(BotState& bot, EventRun& run, const char* why);
	void eventLure(BotState& bot, EventRun& run, const std::shared_ptr<Player>& player);
	void eventLureEnd(BotState& bot, EventRun& run, bool success, const char* reason);

	// Navigation helpers (Phase 1+2)
	bool goTo(BotState& bot, const Position& target, int32_t maxDist = -1);
	// Trace the exact tiles the live walker would take on one leg, at the stock node budget.
	// Backs `/cavebot route`; see the definition in bot_nav.cpp for the parity contract.
	// `wide` selects the fallback search profile (4096-node pool + PATH_WIDE_DIST box) that
	// goTo() escalates to when the chunked search fails.
	bool botTraceLegPath(const std::shared_ptr<Player>& mover, const Position& from, const Position& to,
		int32_t arrivalDist, std::vector<Position>& outTiles, bool wide = false);
	// Replays goTo()'s full chunk-walk-repath loop over a leg — the faithful version, since the
	// live walker never solves a long leg in a single search.
	bool botTraceLegWalk(const std::shared_ptr<Player>& mover, const Position& from, const Position& to,
		int32_t arrivalDist, std::vector<Position>& outTiles, std::string& outNote);
	bool goToWithDoors(BotState& bot, const Position& target, int32_t maxDist = -1, WaypointType wpType = WaypointType::NODE);
	// One unchunked wide search, bounded per bot (cooldown) and per tick (global cap). Callers:
	// PLEG, planScopedWalk's ZLEG and the FC machine's planned-hop ZLEG (#130) -- the last is NOT a
	// rare caller, see the definition. `site` labels the log line (the leg's logPrefix).
	bool goToWide(BotState& bot, const Position& target, int32_t maxDist, const char* site = nullptr);
	bool isAtPosition(const Position& a, const Position& b, int32_t range = 3) const;
	bool tryOpenDoors(BotState& bot, const std::shared_ptr<Player>& player, const Position& targetPos);
	bool tryOpenDoorAt(BotState& bot, const std::shared_ptr<Player>& player, const Position& doorPos);
	bool tryOpenAdjacentDoor(BotState& bot, const std::shared_ptr<Player>& player);
	bool tryOpenDoorsOnTrail(BotState& bot, const std::shared_ptr<Player>& player);
	bool tryPathToHuntDoor(BotState& bot, const std::shared_ptr<Player>& player);

	// City route navigation
	void loadCityRoutesCsv(std::unordered_map<uint32_t, CityRouteGraph>& outGraphs,
	                       std::vector<Waypoint>& outAdvStone);
	std::string detectNearestPOI(uint32_t townId, const Position& pos) const;
	std::string findBestRouteSource(uint32_t townId, const Position& pos, const std::string& dstPOI,
		const std::unordered_set<std::string>& excluded) const;
	const std::vector<Waypoint>* findCityRoute(uint32_t townId, const std::string& src, const std::string& dst) const;
	// Player-free core: looks up route, populates bot.cityRouteWps/Idx, sets followingCityRoute.
	// Used by live startCityRoute (which adds castLog) and by virtual sim phase handlers.
	// Resolve src->dst the way loadCityRouteCore does (direct pair, then multi-hop chain), so the
	// /cavebot splice audit and the runtime cannot disagree about what a route IS. `chainKey`
	// receives "src>dst" or "src>mid>dst" — the splice cache keys on it, and it must carry the
	// whole chain because multi-hop tie-breaks are shuffled per botSeed.
	const std::vector<Waypoint>* resolveCityRoute(uint32_t townId, const std::string& src,
	                                              const std::string& dst, std::vector<Waypoint>& scratch,
	                                              std::string& chainKey, uint32_t botSeed = 0) const;
	bool loadCityRouteCore(BotState& bot, const std::string& srcPOI, const std::string& dstPOI);
	bool startCityRoute(BotState& bot, const std::string& srcPOI, const std::string& dstPOI);
	// #289: how a city route walk ended, for the caller that has to tell a finished route from an
	// abandoned one. `rerolled` = the mid-route [JITTER_REROLL] dropped it on purpose.
	struct CityRouteEnd {
		bool rerolled = false;
		bool aborted = false;
		size_t idx = 0;
		size_t size = 0;
	};
	bool followCityRoute(BotState& bot, CityRouteEnd* end = nullptr);

	// #6 per-waypoint ranking (bot_wprank.cpp): how often bots pass, get stuck at, skip, are teleported
	// past, or fail a floor change / door at each AUTHORED waypoint. Counted on events only (never per
	// tick) into a fixed, allocation-free table; `[WP_RANK]` every 30 min, `/cavebot wprank`. A hunt
	// waypoint is keyed (script, phase, index in phase); a city-route waypoint by its POSITION, because
	// route lists are spliced and chained at load (an index there is not a CSV row). Planner legs
	// (PLEG / ZLEG) are generated, not authored, and are not counted.
	enum class WpRankEv : uint8_t { PASS, STUCK, SKIP, OFFFLOOR, TELEPORT, FC_FAIL, DOOR_FAIL };
	// followWaypoints' hooks: `prefix` is the walker's logPrefix (TRAVEL_TO / PATROL / LEAVING / ROUTE).
	void wpRankFollow(const BotState& bot, const std::string& prefix, const std::vector<Waypoint>& wps, size_t idx,
	                  WpRankEv ev);
	void wpRankHunt(uint32_t scriptId, HuntPhase phase, const std::vector<Waypoint>& wps, size_t idx, WpRankEv ev);
	// An event raised outside followWaypoints (FC machine, door helpers): charged to the bot's current
	// authored cursor -- its hunt phase waypoint (not while it has a target), else its city-route waypoint.
	void wpRankCursor(const BotState& bot, WpRankEv ev);
	void wpRankRoutePos(const BotState& bot, const Position& pos, WpRankEv ev);
	// The virtual twin's passes over [from, to) (it never fails, so it has no other events).
	void wpRankVirtual(const BotState& bot, const char* site, const std::vector<Waypoint>& wps, size_t from, size_t to);
	void wpRankRollupTick(); // from the 60 s block; self-gated to every 30 min
	std::string wpRankCommand(const std::string& args);

	// Unified waypoint-following (used by city routes, travel, leaving, patrol)
	struct WaypointFollowConfig {
		int32_t globalTimeoutMs = 300000;
		int32_t perWpStuckMs = 30000;
		// Planner approaches measure time without better waypoint distance. The global
		// timeout still measures time without an index change; authored routes keep their
		// existing per-waypoint elapsed-time behavior unless explicitly opted in.
		bool trackMovementProgress = false;
		bool enableLookaheadSkip = false;
		bool enableTeleportStand = false;
		// False on planner legs (both ZLEGs). They end next to a teleport, and the floor-change code steps
		// onto it: the step in followWaypoints resets the floor change, which would free the very leg it follows.
		bool stepOntoTeleports = true;
		int32_t zChangeGraceMs = 500;
		std::string logPrefix = "WP";
		// Planner legs (PLEG, both ZLEGs). When a waypoint's ordinary chunked walk fails, escalate to the
		// unchunked wide search (4096 nodes, PATH_WIDE_DIST box) — the same tier planScopedWalk's
		// direct search uses. A leg's first waypoint is usually a DOOR, and a door reachable only
		// by a dogleg is precisely what the chunked walker cannot solve: it aims at a straight-line
		// interpolated point that lands inside the building. Left false for hunt/city/quest routes,
		// whose per-tick population is exactly what made the old goTo-level wide search a 5.7s
		// dispatcher stall (see goToWide's own cooldown).
		bool wideSearchOnFail = false;
		// #228: a hunt patrol is a LOOP. An unreachable waypoint resumes at the nearest walkable one
		// within the next WP_RESUME_CYCLIC_WINDOW waypoints only: right after a lap wrap the lap's own
		// tail is the nearest, and resuming there would wrap again forever.
		bool cyclicRoute = false;
		// Where the bot goes on after the route's LAST waypoint (travel_to: the patrol's first one).
		// Decides whether a last NODE on a stair is stepped onto; null = not known, it is walked up to.
		// A last waypoint on a stair (NODE or STAND) is done once the bot stands on this position's floor.
		const Position* continuesAt = nullptr;
	};
	// #228: an authored route's waypoint the walker cannot reach. Called on a failed search: resume at the
	// waypoint the bot can WALK to soonest (step field, no skipping past an action/floor-change
	// waypoint) and walk the field's own path there. False = nothing walkable from here (or already
	// tried from this tile); the caller backs off and eventually skips.
	bool recoverUnreachableWp(BotState& bot, const std::shared_ptr<Player>& player,
		const std::vector<Waypoint>& waypoints, size_t& waypointIdx, const WaypointFollowConfig& config);
	static constexpr size_t WP_RESUME_CYCLIC_WINDOW = 15;
	// #422: recovery resumes at the EARLIEST candidate whose walk is <= nearest * MULT + SLACK steps, not
	// at the nearest one: a bot on its route whose chunked walk failed (a dogleg beyond the direct-first
	// band) walks the rows in sequence. Hunt 71 travel_from: wp 38 at 59-62 steps vs wp 42 at 28-31 ->
	// cap 88-94, wp 38 kept. A bot 60+ steps off its route with a row 5 steps away still resumes there.
	static constexpr int32_t WP_RECOVER_SEQ_MULT = 2;
	static constexpr int32_t WP_RECOVER_SEQ_SLACK = 32;
	// #238: the cursor's waypoint is on another floor and nothing on this floor leads onto it (no
	// walk-on-FC tile under it). RESUMED = cursor moved to a later waypoint on the bot's floor that the
	// step field reaches (the caller re-evaluates it this tick); HOP = a planned floor change toward the
	// waypoint was handed to the FC machine (the route waits for it); WAIT = the z-plan is deferred
	// (cold cache), retry next tick; NONE = neither: the caller's z-mismatch skip runs as before;
	// SKIPRUN = the planner found no route for WP_OFFFLOOR_NOPLAN_RUN waypoints in a row while the bot
	// stood on one tile: the cursor fast-forwards to where the old skip chain would have ended up -- the
	// next waypoint on the bot's floor, a teleport waypoint, or the route's end -- without the ~1.8 s
	// stand per waypoint. The outcome is the old one (lap boundary, travel_to arrival fallback, route
	// end), only the standing is gone.
	enum class OffFloorWp : uint8_t { NONE, RESUMED, HOP, WAIT, SKIPRUN };
	OffFloorWp recoverOffFloorWp(BotState& bot, const std::shared_ptr<Player>& player,
		const std::vector<Waypoint>& waypoints, size_t& waypointIdx, const WaypointFollowConfig& config);
	// Floor hops one waypoint may take (a route that is several floors off), and the deferred-plan wait.
	// #299: MAX_HOPS is the floor of the budget, not the budget: the first plan for a waypoint sets it to
	// that plan's hop count + 1, up to WP_OFFFLOOR_HOP_CAP. Edron's 2-waypoint shrine routes need 5 hops
	// from the temple (up 2, down 3) and 7 from the depot; Kazordoon's depot<->boat (z8<->z15) and
	// carpet (z0) legs 4-11. At a flat 4 the waypoint was skipped one hop short, and the shrine walk
	// re-ran the route until its 5-min timeout (Korvas Mistmantle, #288's window).
	static constexpr uint8_t WP_OFFFLOOR_MAX_HOPS = 4;
	static constexpr uint8_t WP_OFFFLOOR_HOP_CAP = 12;
	// #299: on a patrol LAP, the resume-on-this-floor step first looks only this many waypoints ahead,
	// then tries the hop to the cursor's own floor, and only then the full WP_RESUME_CYCLIC_WINDOW.
	// Resuming 14 waypoints ahead skipped half of hunt 80's lap, every lap.
	static constexpr size_t WP_OFFFLOOR_CYCLIC_NEAR = 4;
	static constexpr int64_t WP_OFFFLOOR_WAIT_MS = 3000;
	static constexpr uint32_t WP_OFFFLOOR_NOPLAN_RUN = 3;
	// #228: abortHunt skips the recovery route (and the temple teleport) within this many tiles of the
	// bot's home temple.
	static constexpr int32_t HUNT_ABORT_IN_TOWN_DIST = 40;
	struct WaypointFollowResult {
		bool inProgress = true;
		bool advanced = false;
		bool aborted = false;
		bool rerolled = false; // #289: aborted by the mid-route jitter reroll, not by a failure
		// Cursor advancement can also mean a skip. Record the exact waypoint
		// acknowledged by arrival/action for consumers that execute a portal.
		std::optional<size_t> lastReachedIndex;
	};
	WaypointFollowResult followWaypoints(BotState& bot, const std::vector<Waypoint>& waypoints,
		size_t& waypointIdx, uint32_t& skipCount, const WaypointFollowConfig& config);
	// #288: after a `hole(P)` is crossed, step the cursor over the `stand(P)` that follows it.
	void skipHoleDupStand(BotState& bot, const std::vector<Waypoint>& waypoints, size_t& waypointIdx,
	                      const Position& holePos, WaypointFollowResult& result, const std::string& prefix);

	// Monster blocking
	bool tryAttackBlockingMonster(BotState& bot);
	// #368 item 3 / #377 item 6: drag a movable solid item off the bot's next walk tile (bot_liveness.cpp).
	MoveBlockerPush pushMovableBlocker(BotState& bot, const std::shared_ptr<Player>& player,
	                                   const std::shared_ptr<Tile>& tile, Direction dir);
	// #31: drag a pushable monster off `at` (next to the bot) to a free neighbour tile, not onto
	// `keepFree` (the walk's next tiles, a lure's goal / machine tiles), never `protectId` (bot_liveness.cpp).
	CreaturePush pushBlockingCreature(BotState& bot, const std::shared_ptr<Player>& player, const Position& at,
	                                  const std::vector<Position>& keepFree, uint32_t protectId, const char* why);
	void resolveCreaturePush(BotState& bot);
	// #31: the golem this bot holds on a cake lure (0 = none), so the walk hook never pushes it (bot_event.cpp).
	uint32_t eventLureGolemOf(uint32_t guid) const;

	// NPC blocking — squeeze past an NPC standing in a narrow corridor when A* has
	// found no route around it (e.g. Roshamuul temple). See implementation for the
	// "no other choice" + forward-progress guards.
	bool tryStepPastBlockingNpc(BotState& bot, const Position& target);

	// #166 bot-to-bot blocking (bot_nav.cpp). probeBotBlocker runs ONE creature-blind A* after an
	// ordinary search failed and names the first creature on that path (rate-limited per bot and
	// per tick; a repeat inside the window returns the cached answer). noteBotBlocked is the
	// [BOT_BLOCKED] telemetry.
	const BotBlockProbe& probeBotBlocker(BotState& bot, const Position& target, int32_t maxDist, bool botsOnly = false);
	void noteBotBlocked(BotState& bot, const char* site, const Position& target, const BotBlockProbe& pr);
	void noteWalkthroughStep(BotState& bot, const std::shared_ptr<Player>& player); // [WALKTHROUGH]
	// A tile that holds one player at a time (in front of a depot locker) and is taken by somebody else.
	static bool isTakenSingleTile(const Position& pos, const std::shared_ptr<Player>& self);
	std::string sharedDepotTiles60s(); // [DEPOT_SHARE], shared= must stay 0
	static const char* walkthroughWhy(const std::shared_ptr<Player>& self, const std::shared_ptr<Creature>& other); //
	void tickGangLeave(BotState& bot);           // [GANG_LEAVE] clock for ex-raid members
	void noteGangStall(BotState& bot, const std::shared_ptr<Creature>& victim); // [GANG_STALL]
	std::string gangForceRaid(const std::string& args); // `gangtest` debug hook (bot_combat.cpp)
	// #166 fix (bot_nav.cpp): after a walk failed because a BOT stands in it, queue up behind it or
	// ask it to step aside. NONE = not handled (the caller counts the failure as before).
	BotYieldResult resolveBotBlock(BotState& req, const BotBlockProbe& pr, const char* site);
	bool botCanGiveWay(const BotState& b, int64_t now) const; // idle, awake, not fighting/party/pinned/raid
	bool tickYieldHold(BotState& bot, const std::shared_ptr<Player>& player); // true = stepping aside, own AI skipped
	void clearBotYield(uint32_t guid);
	// #267: a search just FOUND `steps` steps to `aim`. True = do not walk them: a bot stands in the
	// creature-blind way and the path detours DETOUR_EXTRA_MIN+ round it, and the yield engaged
	// (queued behind it / it steps aside / wait). False = walk the path (the common, O(1) case).
	bool holdBotDetour(BotState& bot, const Position& aim, int32_t arrival, size_t steps, const char* site);

	// Depot locker
	Position findReachableDepotLocker(BotState& bot);

	// Wake-from-hibernation safe-position picker. If virtualPos is unsafe (wall,
	// FC, teleport, depot box, magic field, etc.), walks back through the bot's
	// route chain to find a safe prior waypoint. Falls back to town temple if
	// no safe waypoint exists. See implementation comment for the per-state
	// route mapping.
	// Now non-const + takes non-const BotState because Phase F rewinds the bot's
	// waypoint index (cityRouteIdx / huntWaypointIdx / advStoneRouteIdx) atomically
	// with the chosen wake position. Without the rewind, live AI's followWaypoints
	// sanity check would trip after wake when virtualPos was unsafe and walkBack chose
	// a much earlier waypoint than the current index.
	// BOT_LIVENESS (2026-06-13): proximityWake=true additionally relocates a bot that
	// would wake INSIDE a viewer's screen to an upstream off-screen route NODE so it
	// walks into view (HUNTING patrol/leaving + AdvStone only — the routes that survive
	// hibernation). Non-qualifying states fall through to on-screen placement + the
	// wakeBot login sparkle. Teleport/explicit wakes pass false (no relocation).
	Position chooseWakePosition(BotState& bot, const Position& virtualPos, bool proximityWake);

	// FC-safe placement check shared by chooseWakePosition and chooseSafePartyFollowPos:
	// true if a bot must NOT be teleport-placed on tile p (wall/blocking, any FLOORCHANGE
	// direction, teleport tile, depot box, magic field, quest/aid MoveEvent tile, or a
	// pathfinding-rejected stack). Extracted so party placement reuses the exact wake-safety
	// mask, not a weaker copy.
	bool isUnsafeWakeTile(BotState& bot, const Position& p);

	// FC-safe placement of a party support near the leader. Like chooseWakePosition's spiral
	// but de-collides against a caller-owned per-tick set (NOT burstReservedTiles_) and falls
	// back to `center` (stacking) rather than the temple — a follower must never be flung to
	// temple. Used by the party-follow teleport paths so supports never land on a ladder/hole
	// and never stack on the leader's exact tile.
	// #277: returns an UNSET position (x==0) when nothing safe is free within 5 tiles -- never the
	// unvetted `center`. Party callers go through choosePartyPlacement below.
	Position chooseSafePartyFollowPos(BotState& bot, const Position& center,
		std::unordered_set<uint64_t>& reservedThisTick);

	// #277: where a party member may be put near its leader. chooseSafePartyFollowPos first; then a
	// SAFE tile held only by its own party mates (they walk through each other); then, for a one-shot
	// site or after PARTY_POS_WIDE_AFTER_MS without a position, a safe free tile 6-10 away with a walk
	// to the leader. Unset = no position: the caller must NOT teleport and leaves the member where it
	// stands; [PARTY_POS] wait/resolved measure it. `paced`: the follow sites that run every tick (one
	// search per second per member while waiting).
	Position choosePartyPlacement(BotState& bot, const Position& leaderPos,
		std::unordered_set<uint64_t>& reserved, const char* site, bool paced);
	void partyPosDone(uint32_t guid, const char* how);

	// BOT_HUNT_ENTRY_AND_TELEPORT_SAFETY Phase 3/4. Shared spiral/temple/login tail for every
	// "this tile is unusable, find another" path. `reserved` is by reference because the three
	// callers have deliberately different reservation scopes (wake burst / per-tick party set /
	// per-call temporary); `allowTempleFallback` is false for party follows, which must stack
	// near the leader rather than be flung to temple. Returns an unset Position on total
	// failure so the caller decides.
	Position safePlacementTail(BotState& bot, const Position& center,
		std::unordered_set<uint64_t>& reserved, bool allowWideRings, bool allowTempleFallback,
		const char* site);

	// Vet a BOT_TELEPORT destination. internalTeleport skips queryDestination, so a bot placed
	// on a floor-change tile just stands there while the follower thinks it arrived. Pass
	// route+idx to allow a bounded backward rewind (index is rewound atomically with the
	// returned position); pass nullptr at sites that teleport onto a TELEPORT waypoint, where
	// rewinding across an unwalkable synth bridge would strand or loop the bot.
	Position safeTeleportLanding(BotState& bot, const Position& desired,
		const std::vector<Waypoint>* route, size_t* idx, const char* site);

	// BOT_LIVENESS (2026-06-13): true if position p falls inside the CLIENT viewport
	// (ProtocolGame::canSee, protocolgame.cpp:1943 — asymmetric 8/6 box, signed offsetz,
	// surface/underground cross-z cutoffs) of ANY current anchor (real player or
	// cast-watched bot, from currentAnchorPts_). margin expands the box on all sides to
	// account for an anchor walking toward p before the bot can move. Used to decide
	// off-screen wake placement (margin>0) and the login sparkle (margin=0).
	bool wouldBeSeenByAnchor(const Position& p, int margin) const;

	// #275 in-view guard (bot_inview.cpp; see s_inViewGuardOn). inViewOf: which anchors can see p
	// (margin as wouldBeSeenByAnchor). `stale` = a non-fresh anchor sees it, `any` = any anchor does;
	// `who` = the first seeing anchor (non-fresh preferred).
	struct InViewHit { bool any = false; bool stale = false; Position who; };
	// #312: `excludeId` skips the anchor with that creature id (a camera bot is its own anchor until
	// the next refresh after its viewer leaves; it must neither refuse its own hibernate nor count it).
	InViewHit inViewOf(const Position& p, int margin, uint32_t excludeId = 0) const;
	// Where a hibernated bot that an anchor can see should materialise instead: an off-screen route
	// NODE or a staging tile. Pure (nothing applied): wakeBot applies the index rewind only once the
	// density gate granted the wake. `at` unset = none exists. `cascade` = a party co-wake member,
	// which may always stage (it follows its leader from wherever it lands).
	struct InViewPlan {
		Position at;
		const char* kind = "none";   // route-hunt | route-adv | route-city | stage | travel | phase | tparrive-adv
		bool crossFloor = false;     // #312: the staging tile is on another floor (findInViewStagingTileZ)
		uint8_t rewind = 0;          // 0 none, 1 huntWaypointIdx, 2 advStoneRouteIdx, 3 cityRouteIdx
		size_t idx = 0;
		// #315 (4): the staging search ran for this plan (wakeBot counts it only for a REAL wake).
		bool searched = false;
		// #315 (1): `at` is a teleport landing (on screen by design): materialise with the teleport
		// effect. `tpArrival` = the landing itself (`at` may be a free neighbour), `tpVia` = what lands
		// there. `tpCooling` = a landing existed but its arrival gap had not passed (the plan failed).
		bool tpArrival = false;
		bool tpCooling = false;
		Position tpLanding;
		std::string tpVia;
	};
	// `allowTp` (#315): a teleport arrival may be planned (the wake's own, non-cascade plan only: the
	// landing gap could not be honoured across a cascade's members).
	InViewPlan planInViewWalkIn(BotState& bot, const Position& virtualPos, bool cascade, bool allowTp = false);
	// #315 (1): the teleport landing a bot at `from` can walk from (BFS with walk-on floor changes, as
	// findInViewStagingTileZ), nearest first: the Adventurer's Stone destination and every map teleport
	// whose landing is within `radius` and whose source no anchor sees. `at` = the landing or a free safe
	// neighbour of it. Unset = none (`cooling` = one existed but its arrival gap has not passed).
	struct InViewTpArrival { Position at; Position landing; std::string via; bool cooling = false; };
	InViewTpArrival findInViewTeleportArrival(BotState& bot, const Position& from, int32_t radius, uint32_t budget);
	// #315 (1): `/cavebot inview tpscan`: every teleport landing (+ the stone's) whose walk-on flood (same
	// rules, INVIEW_STAGE_RADIUS) is closed, i.e. a room only a teleport reaches. Bot_zgraph.cpp.
	std::string inViewTpScan(const std::string& args);
	// #315 (3/5): `/cavebot inview test phase|landing|at ...` -- forced ambient wakes. bot_inview.cpp.
	std::string inViewTestCommand(const std::string& args);
	// BFS (same floor, botSpliceWalkableAt) out of `from`: the nearest tile no anchor can see
	// (margin) that is also safe to place on. Lives in bot_zgraph.cpp for the flood helpers.
	Position findInViewStagingTile(BotState& bot, const Position& from, int32_t radius, uint32_t budget, int margin);
	// #287: the same search continued through walk-on floor changes (stairs/ramps/holes of the portal
	// graph), returning only a tile on ANOTHER floor. Used when the bot's own floor is all on screen
	// (a dock pier, a depot storey): TRAVELING (#287), and since #312 every staged kind.
	Position findInViewStagingTileZ(BotState& bot, const Position& from, int32_t radius, uint32_t budget, int margin);
	// Starts the walk back after a wake placed an IDLE/DWELLING bot off-screen; `pre` holds what the
	// bot was doing before the wake's own cleanup cleared it.
	void beginInViewWalkIn(BotState& bot, InViewWalkIn pre);
	// doIdle hook: the staged walk-in arrived (or was overridden). True = consumed the tick.
	bool tryInViewWalkInArrival(BotState& bot);
	// #287: doTraveling hook (and since #312 doHunting's). A phase walk-in in flight walks the bot back
	// to where it woke; true = consumed the tick. On arrival (or give-up) it returns false and the
	// phase machine resumes from that tile.
	bool tickInViewPhaseWalkIn(BotState& bot);
	// #312 (1): wakeBot's landing re-check. chooseWakePosition may move the bot (unsafe virtual tile ->
	// route walk-back / ring / temple; an occupied plan tile -> ring spread) onto a screen the guard
	// never approved. Re-plans from the landing (placeAt/plan/pre updated); false = no off-screen
	// alternative, and wakeBot holds the wake.
	bool inViewReplanLanding(BotState& bot, Position& placeAt, InViewPlan& plan, InViewWalkIn& pre, bool cascade);
	// #312 (4): a party co-wake must not pop any member in. The first hibernated member an anchor sees
	// that no walk-in can place off screen, or nullptr (otherwise wakeBot holds the whole party).
	const BotState* inViewCascadeBlocker(uint32_t initiatorGuid);
	// #312 (3): a deferred rescue whose landing an anchor can see is applied off-world when the bot
	// hibernates (its virtual twin continues from the landing) instead of teleporting the body there
	// for an instant. bot_realism.cpp.
	void applyPendingRescueOffWorld(BotState& bot, const char* why);
	// #287: the visible-bot census behind visSamples/visSum/visMax (inViewRollAndLog's cadence).
	void inViewSampleVisible(int64_t nowMs);
	// Anchor freshness bookkeeping, called by refreshAnchorsIfStale after currentAnchorPts_ is built.
	void inViewTrackAnchors(const std::vector<std::pair<uint32_t, Position>>& anchors);
	// hibernateBot gate. True = refuse (the bot or a cascade member is on screen). `path` = caller tag.
	bool inViewRefusesHibernate(BotState& bot, const char* path);
	std::string inViewReport(const InViewStats& s, const char* window) const;
	void inViewRollAndLog(int64_t nowMs);
	std::string inViewCommand(const std::string& args);

	// POI selection
	const BotPOI* selectNextPOI(BotState& bot);

	// BOT_LIVENESS_PACK Phase C: per-tick liveness behaviors (turn-in-place, idle
	// drop-and-pickup fidget, AFK loitering micro-actions). Called from doIdle +
	// doDwelling. All gated against combat/walking/FC/dummy-training states.
	void tickLivenessBehaviors(BotState& bot);

	// BOT_LIVENESS_PACK: idle litter drop. Called every tick from doIdle + doDwelling.
	// When a bot has been stationary >=1s in IDLE/DWELLING with no errand (and not in
	// combat/PvP/hunt/FC/dummy-training), rolls a chance to drop ONE cheap NPC-buyable
	// item (safeFidgetItemIds_) on its tile. Drop-only: no pickup. One roll per stop,
	// at most one drop per awake session (fidgetDroppedThisWake, reset in wakeBot).
	void maybeFidgetDrop(BotState& bot);

	// Minimum gap between full mount re-rolls (dismount + fresh botMountChancePct flip +
	// fresh model) for one guid. Must clear the hibernate/wake churn cycle, not just the
	// average case: bot_hibernation.lua's HYSTERESIS_MS = 30000 is the per-cycle hibernate
	// delay, and commit 8125052a4 measured live proximity-wake oscillation at ~26-31s end to
	// end for cast-watched bots sitting at the edge of a viewer's radius. 120s clears two
	// back-to-back cycles with margin, so an observed bot never visibly swaps mounts
	// mid-session, while a bot genuinely away for minutes still gets fresh variety.
	static constexpr int64_t MOUNT_REROLL_MIN_INTERVAL_MS = 120000;

	// Draw a fresh mount intent + model for a genuinely new session. Called from the three
	// reconnect paths (activateBot / wakeBot / reactivateBotForReload); self-throttling, so
	// no caller needs to know whether its wake was churn or real.
	void rollMountForReconnect(BotState& bot, const std::shared_ptr<Player>& player);

	// Steady-state retry: mount the bot the moment it is outside a PZ and still unmounted.
	// Player::toggleMount(true) hard-fails inside a protection zone while
	// toggleMountInProtectionZone is false, and most bots reconnect standing in town, so the
	// roll at reconnect is not enough on its own — without this the intent is simply lost.
	void tryOpportunisticMount(BotState& bot, const std::shared_ptr<Player>& player);

	// BOT_LIVENESS_PACK Phase C.5: wrapper around player->startAutoWalk that may
	// insert a short pause before issuing the walk. Gated against combat / FC /
	// hunt-target so chase paths never pause. Hard cap of botWalkPauseMaxPerRoute
	// pauses per route (bot.pausesThisRoute, reset on doActivityReroll).
	void botStartAutoWalk(BotState& bot, const std::shared_ptr<Player>& player,
	                      const std::vector<Direction>& dirs);

	// True if a real player (non-bot) or a cast-watched bot is on `bot`'s screen.
	// Result is cached per-bot for ~500ms (walkObservedCache) so the observed-tier
	// walk pause doesn't run a Spectators::find<Player> scan on every walk step.
	bool botWalkObserved(BotState& bot, const std::shared_ptr<Player>& player);

	// #198 movement realism (bot_movement.cpp). Every behaviour acts only on a WATCHED bot:
	// botMoveObserved = its own cast has viewers, or botWalkObserved (a real player or a cast-watched
	// bot on its screen; 500 ms cache).
	bool botMoveObserved(BotState& bot, const std::shared_ptr<Player>& player);
	// Fills `shape` for this goTo search and returns true when the bot is watched and the shape is
	// enabled; draws the per-walk salt and the diagonal / wall-offset rolls when the walk is new.
	bool botMoveShapeFor(BotState& bot, const std::shared_ptr<Player>& player, const Position& target, BotPathShape& shape);
	// processBot: remember the step just taken (U-turn test).
	void botMoveNoteStep(BotState& bot);
	// botStartAutoWalk: a U-turn hesitation or a door / stair hold. Returns true when it scheduled
	// the walk itself (the caller must not issue it).
	bool botMoveHoldWalk(BotState& bot, const std::shared_ptr<Player>& player, const std::vector<Direction>& dirs);
	// An observed mid-street pause that rolled: true = it was moved to the next door / stair.
	bool botMoveDeferPause(BotState& bot, int32_t pauseMs);
	// A door just opened / the bot is about to step onto stairs: maybe stop there briefly.
	void botMoveDoorOpened(BotState& bot, const std::shared_ptr<Player>& player, const Position& doorPos);
	bool botMoveStairHold(BotState& bot, const std::shared_ptr<Player>& player, const Position& stairPos);
	// Facing: the NPC greeted, the player answered, a player passing an idle bot.
	void botMoveFaceNpc(BotState& bot, const std::shared_ptr<Player>& player);
	void botMoveFaceCreature(BotState& bot, const std::shared_ptr<Player>& player, const Position& at, const char* why);
	bool botMoveIdleFacing(BotState& bot, const std::shared_ptr<Player>& player);
	int32_t botMoveFaceSpeakerPct(const BotState& bot); // personality-scaled chance
	bool botMoveLogFor(const std::shared_ptr<Player>& player); // per-event journal lines for this bot?
	void botMoveForget(uint32_t guid);
	std::string botMove60sSummary();

	// #120: the observed-tier pause used to be rolled once, when a walk was ISSUED -- usually
	// off-screen, since a bot is issued its path before it walks into view. A guid in this set is
	// walking a path whose observed-tier roll has not happened yet (the walk was issued while
	// nobody watched); maybeObservedMidWalkPause gives it that one roll on the first tick the walk
	// IS watched, and can pause the bot mid-walk. Erased once rolled, or when the queue drains.
	std::unordered_set<uint32_t> s_walkObsPending;
	std::unordered_map<uint32_t, int64_t> s_walkObsNextCheckMs; // per-bot scan throttle (1 s)
	void maybeObservedMidWalkPause(BotState& bot, const std::shared_ptr<Player>& player);
	// Shared tail of botStartAutoWalk and the mid-walk roll: schedule `dirs` to be replayed after
	// `pauseMs` (stale-replay guarded), record it for status/audit.
	void scheduleWalkPause(BotState& bot, std::vector<Direction> dirs, int32_t pauseMs, bool observedTier,
	                       uint8_t wb, const char* where);

	// #144: walk-desync detector. Stock Creature::onCreatureWalk pops a direction BEFORE the move
	// is tried; when the move fails (a creature on the next tile) it only sends sendCancelWalk() to
	// a client. A human's client then drops its queue; a bot has none, so the rest of its queue runs
	// one tile off the planned line, into walls. issueAutoWalk is the ONLY place the engine hands a
	// queue to the server (every botStartAutoWalk exit and the walk-pause replay go through it) and
	// it remembers that queue and where the bot stood; checkWalkDesync (once per awake-bot tick,
	// processBot) replays the consumed directions from there, and when the bot is not where they
	// lead it drops the rest of the queue so the state handler re-plans from the real tile.
	// Live-only by construction: a hibernated bot has no Player and no queue (the virtual sim moves
	// bot.currentPos itself and never fails a step).
	struct WalkTrack {
		std::vector<Direction> dirs; // == player->listWalkDir at the last in-sync check (back = next)
		Position basePos;            // where the bot stood at that check
		uint8_t retries = 0;         // bumps retried as issued in the current blocking episode
	};
	std::unordered_map<uint32_t, WalkTrack> walkTrack_;
	// Forced re-plan budget (review round 1): WALK_DESYNC_BURST drops per window, the window doubling
	// (2 s, 4 s, 8 s, 16 s) while drops keep landing on the same tile, back to 2 s at any other tile.
	struct WalkDesyncLimit {
		int64_t windowStartMs = 0;
		uint8_t dropsInWindow = 0;
		uint8_t sameTileStreak = 0;
		Position lastDropPos {};
	};
	std::unordered_map<uint32_t, WalkDesyncLimit> walkDesyncLimit_;
	std::unordered_map<uint32_t, int64_t> walkDesyncAwaitReplan_;   // guid -> when its queue was dropped
	std::unordered_set<uint32_t> walkDesync60sBots_;
	uint32_t walkDesync60sCount_ = 0;     // desyncs seen (bot off its queue's line, queue not empty)
	uint32_t walkDesync60sRetried_ = 0;   // ... still on the line: the same walk re-queued (no search)
	uint32_t walkDesync60sCleared_ = 0;   // ... queue dropped (forced re-plan)
	uint32_t walkDesync60sReplans_ = 0;   // ... and a fresh walk was issued within 2 s of the drop
	uint32_t walkDesync60sCooldown_ = 0;  // ... over the per-bot budget: left to stock, re-baselined
	uint32_t walkDesync60sDropped_ = 0;   // tracking abandoned: z change / teleport / foreign queue
	uint32_t walkDesync60sLogged_ = 0;    // per-event journal lines this window (capped)
	// #325: desyncs whose expected cell is a scripted step-in cell (a MoveEvent on the position or on
	// an aid/uid an item there carries): a quest barrier / storage-gated teleport pushing a bot that
	// lacks the storage back. Acceptance ~0; the top cell names the gate (bot_storages.csv).
	uint32_t walkDesync60sGate_ = 0;
	// #357: desyncs whose refused step met a refusal that cannot change (wall, no tile / ground,
	// uninvited house, bounced off a floor-change / teleport tile): re-planned without the retries.
	uint32_t walkDesync60sFast_ = 0;
	std::unordered_set<uint32_t> walkDesync60sGateBots_;
	std::unordered_map<Position, uint32_t> walkDesync60sGateCells_;
	// #328 item 5: the unreachable-gate fallback. A BOUNCE is a desync at a gate cell (a scripted step-in
	// cell, or a level door above the bot's level) after which the bot stands off its line or nothing on
	// the cell refuses it: the cell let the bot in and a script put it back. A gate whose level is known
	// and above the bot's (a level door, a gate_cells.csv cell) is abandoned on the FIRST bounce; any other
	// gate after GATE_BOUNCE_LIMIT bounces at one gate (Chebyshev 1: the Goroma barrier is 3 cells) within
	// GATE_BOUNCE_WINDOW_MS abandons that target (abandonGateTarget): the hunt aborts (a party support
	// leaves the party), a route / travel is dropped, an idle walk target is cleared. The gate itself
	// stays shut: bots bypass quest / access gates, never level gates. Before: a level-8 bot sent at the
	// Goroma barrier bounced 104 times in 3 minutes and was still bouncing.
	// Journal: `[GATE_BOUNCE] abandon ...` per abandon; the [WALK_DESYNC] 60s line carries
	// `gateBounce= gateMaxRun= gateAbandon=`. Acceptance: gateMaxRun <= GATE_BOUNCE_LIMIT, always.
	static constexpr uint16_t GATE_BOUNCE_LIMIT = 8;
	static constexpr int64_t GATE_BOUNCE_WINDOW_MS = 120000;
	struct GateBounceRun {
		Position cell {};
		uint16_t n = 0;
		int64_t firstMs = 0;
	};
	std::unordered_map<uint32_t, GateBounceRun> gateBounce_; // guid -> the current run
	uint32_t gateBounce60s_ = 0;
	uint32_t gateBounceMaxRun60s_ = 0;
	uint32_t gateAbandon60s_ = 0;
	uint64_t gateAbandonTotal_ = 0;
	// Counts one bounce; true (run copied to `done`) on the GATE_BOUNCE_LIMIT-th: the caller abandons.
	bool noteGateBounce(const BotState& bot, const Position& cell, bool certain, GateBounceRun& done);
	// The gate_cells.csv level of `p` or a cell beside it (same floor), 0 = none.
	uint16_t gateCellLevelNear(const Position& p) const {
		uint16_t best = 0;
		for (int32_t dx = -1; dx <= 1; dx++) {
			for (int32_t dy = -1; dy <= 1; dy++) {
				const auto it = gateCellLevel_.find(Position(static_cast<uint16_t>(p.x + dx), static_cast<uint16_t>(p.y + dy), p.z));
				if (it != gateCellLevel_.end()) {
					best = std::max(best, it->second);
				}
			}
		}
		return best;
	}
	void abandonGateTarget(BotState& bot, const std::shared_ptr<Player>& player, const Position& cell, const GateBounceRun& run,
	                       uint16_t doorReq);
	// The required level of a closed or open level door on `p` (aid - 1000), 0 = none.
	static uint16_t levelDoorReqAt(const Position& p);
	// #328 item 5: gate_cells.csv -- step-in gates that push a bot back below the level its
	// bot_storages.csv row is granted from (the Goroma barrier, Pythius, the snake head, the WotE
	// teleports). A hunt whose route stands on (or beside) such a cell gets a HARD gate level
	// (huntGateLevel_): levelMin is raised to it, and the party team gate never admits a member below
	// it through the tolerance (#508's pct). Level doors (#344 buildLevelGate) feed the same map.
	std::unordered_map<Position, uint16_t> gateCellLevel_;
	std::unordered_map<uint32_t, uint16_t> huntGateLevel_; // script id -> hard per-member level
	void loadGateCellsCsv(std::unordered_map<Position, uint16_t>& out);
	void applyHuntGateCells();
	uint16_t huntGateLevelOf(uint32_t scriptId) const {
		const auto it = huntGateLevel_.find(scriptId);
		return it == huntGateLevel_.end() ? 0 : it->second;
	}
	void issueAutoWalk(BotState& bot, const std::shared_ptr<Player>& player, const std::vector<Direction>& dirs);
	void checkWalkDesync(BotState& bot, const std::shared_ptr<Player>& player);
	void clearWalkDesync(uint32_t guid); // unregister / deactivate / hibernate

	// BOT_LIVENESS_PACK Phase C.2 + D: load chat templates from
	// data/bot_chat/phrases.json. Populates chatCatalog_ + tradeCatalog_.
	void loadBotChatPhrases();

	// Fix #11: hibernated-bot channel chat helper. Called per-bot inside virtualTick.
	// Emits World Chat (3) + Advertising (5) ONLY — never Local Chat (TALKTYPE_SAY)
	// since hibernated bots are off-world and have no spectators. Gated by
	// livenessCfg_.hibernatedChatEnabled.
	void tickHibernatedChat(BotState& bot);

	// Emit a chat message in the given category. Picks a template (with anti-repeat
	// LRU check), runs placeholder substitution, gates by observer presence for
	// local-say categories, and calls the appropriate emit path:
	//   channelId == 0: g_game().internalCreatureSay TALKTYPE_SAY (local radius)
	//   channelId  > 0: g_chat().talkToChannel (global to channel subscribers)
	// Returns true if a message was actually emitted (chance-roll passed + observer
	// present if required + template found + substitution succeeded).
	bool tryEmitChat(BotState& bot, const std::shared_ptr<Player>& player,
	                  const std::string& category, uint16_t channelId = 0);
	// v2: renders one template — %city/%town/%vocation/%item/%price/%stack plus
	// level-gated %creature/%spawn and %level. Returns "" when a placeholder is
	// unsatisfiable (e.g. no level-coherent creature) so the caller rerolls the
	// template instead of emitting a level-incoherent or half-empty line.
	std::string renderChatTemplate(const BotState& bot, const std::shared_ptr<Player>& player,
	                               const std::string& tmpl, uint8_t botLane);
	// Hash of the lowercased rendered line — key for the global anti-repeat map
	// and the bot_chat_emissions.text_hash telemetry column.
	static uint32_t hashRenderedChat(const std::string& text);

	// Adventurer's Stone trip (POIType::ADVENTURER_STONE)
	bool startAdventurerStoneTrip(BotState& bot);
	void doAdventurerStone(BotState& bot);
	void endAdventurerStoneTrip(BotState& bot);
	// Clear ALL Adventurer's-Stone overlay fields + stop the Lua training loop, WITHOUT
	// touching state / cityRoute / visitedPOIs (callers own those). Shared by
	// endAdventurerStoneTrip and party recruitment (setupSupport / setupVirtualSupport) so a
	// bot pulled into a party while mid-AdvStone-trip stops running doAdventurerStone (which
	// preempts the state switch in processBot) and actually reaches doParty.
	void clearAdvStoneState(BotState& bot);
	// Pass requireZ != 0 to constrain to NODE waypoints on that floor (e.g. require z=7
	// when the sub-activity will go to chest/dummy and the bot can't cross floors mid-
	// phase-1 — see BOT_LIVENESS_PACK Phase A.5). Returns 0 if no candidate matches.
	uint16_t pickAdventurerStoneIdleIdx(uint8_t requireZ = 0) const;
	void selectAdvStoneSubActivity(BotState& bot);
	void stopAdvStoneTrainingIfActive(BotState& bot);

	// Vocation helpers
	uint8_t getBaseVocation(uint8_t vocId) const;
	int32_t getAttackRange(uint8_t baseVoc) const;
	int32_t getHitReach(const BotState& bot, const std::shared_ptr<Player>& player) const; // #352
	botnav::HoldBand getHoldBand(const BotState& bot, int32_t keepDist) const;             // #352

	// Keep-distance helpers
	int32_t getEffectiveKeepDistance(const BotState& bot) const;
	bool findThreatCentroid(BotState& bot, int32_t keepDist, Position& outCentroid, int32_t& outNearestDist);
	bool getRetreatStep(BotState& bot, const Position& threatPos, Direction& outDir);

	// BOT_PVP_REALISM helpers (see bot_engine.cpp "PvP realism" section)
	void pvpResolveHasteSpells();                                       // init: build resolvedHaste_
	int32_t getPvpKeepDistance(uint8_t baseVoc) const;                  // desired PvP distance by voc
	bool pvpCastBestHaste(BotState& bot, const std::shared_ptr<Player>& player); // strongest castable haste
	// #256 (bot_combat.cpp): a raid member never ends its approach inside a protection zone.
	bool gangApproach(BotState& bot, const std::shared_ptr<Player>& player, const Position& vpos, const char* site);
	bool gangHandlePz(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& target);
	void gangReposition(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& target);
	bool pvpDanceStep(BotState& bot, const std::shared_ptr<Player>& player,
		const Position& targetPos, int32_t desiredDist);               // monster-style single-step dance/strafe
	void pvpReposition(BotState& bot, const std::shared_ptr<Creature>& target); // player-aware combat movement
	bool pvpTryPlaceWall(BotState& bot, const std::shared_ptr<Creature>& target, bool fleeing); // magic wall geometry
	bool pvpRunPendingWall(BotState& bot);                             // two-tick: place wall on vacated tile

	// Teleport helpers
	void teleportToTemple(BotState& bot, bool rescue = true);

	// Cast: turn the bot's broadcast on and re-assert its cast_broadcasters row (async). The ONE
	// switch every path that brings a bot back into the world goes through -- activateBot, wakeBot
	// and reactivateBotForReload (#131) -- so a camera login can attach to any awake, registered
	// bot, which is what the cast list (getActiveBotNames) promises. Returns whether the bot was
	// already broadcasting.
	bool enableBotCastBroadcast(uint32_t guid, const std::shared_ptr<Player>& player);

	// Equipment helpers
	void loadEquipmentCsv(std::unordered_map<uint32_t, BotEquipment>& out);
	// preserveBackpack: keep an existing backpack and its contents (reload reactivation, #48);
	// slots, ring, quiver and the idempotent ensure-present seeds still run.
	void equipBot(BotState& bot, bool preserveBackpack = false);
	// #423 round 11: equipBot, then -- when the Player was clean (matched its last save) before it --
	// move the save baseline past what equipBot did. The activation wipe + re-seed of the backpack is
	// recreated on every activation, so saving it would only write a bag the next boot wipes again;
	// a baseline taken before it made ~500 bots save `why=items` within 2 min of every boot.
	void equipBotKeepingSaveBase(BotState& bot, bool preserveBackpack);
	// #423 round 11: `savebase bank <gp>` (global, from bot_market_funding.lua): set every bot Player's
	// bank -- awake and pooled -- to the funding amount its raw SQL just wrote, and move the bank part of
	// the save baseline with it, so the funding is neither saved ~500 times nor undone by a later save.
	std::string saveBaseCommand(const std::string& args);
	void applyBotImbuements(const std::shared_ptr<Player>& player, uint32_t baseVoc);
	// #515 hunt-aware protection imbuements: the protection imbuements on armor / legs / shield follow
	// the elements the hunt's monsters actually deal (parsed once from the datapack's monster Lua),
	// swapped at hunt start like a real player re-imbues. [HUNT_PROT].
	struct HuntProtProfile {
		uint16_t cat1 = 0; // imbuement category of the dominant element (0 = none / not computed)
		uint16_t cat2 = 0; // second element, 0 if negligible
		bool cat2Strong = false; // second element >= 35 % of the elemental damage: the shield takes it
		double physDeathShare = 0.0; // #515 r3: (physical + death) / all damage -- DANGER_GEAR's SSA test
		bool ready = false;
		uint8_t tries = 0; // live monster samples taken without finding any monster
	};
	void buildMonsterDamageProfiles();
	const HuntProtProfile& huntProtProfile(const HuntScript& script);
	void applyHuntProtections(BotState& bot, const std::shared_ptr<Player>& player, const HuntScript& script, const char* why);
	void applyHuntProtectionsForTeam(BotState& bot, const char* why);
	std::unordered_map<std::string, std::array<double, 7>> monsterDmg_; // lower-case name -> dmg/s physical,death,earth,fire,ice,energy,holy
	std::unordered_map<uint32_t, HuntProtProfile> huntProt_;
	void applyBotForgeTiers(const std::shared_ptr<Player>& player);

	// Item search helpers
	std::shared_ptr<Item> findLadderItem(const Position& pos);
	std::shared_ptr<Item> findSewerItem(const Position& pos);

	// Town detection from position. #171: only towns the engine can SERVE (isServiceableTown) are
	// candidates, so a bot near Cobra Bastion / Gray Beach / Candia / Rookgaard is assigned the
	// nearest town that has bot data instead of one whose every activity bin fails.
	// #389: reachability-aware (townPickCore with no planning): the table plus cached planner verdicts;
	// the straight-line town when nothing is known.
	uint32_t findNearestTown(const Position& pos) const;
	// #389: the town a BOT is in. Out on a hunt (HUNTING/COMBAT/FLEEING in TRAVEL_TO/PATROLLING) it is the
	// hunt's town when the table allows it (why=hunt); else townPickCore, which queues planner verdicts for
	// far temples (townPickJobTick). While a verdict is pending the bot keeps its current town only when
	// townPickKeepable() says so (round 5); else the straight / fail-safe pick, as on main. Logs [TOWN_PICK]
	// once per change when the pick is not the straight-line one. syncTownIdToPos and the per-step detect
	// use it.
	uint32_t pickBotTown(const BotState& bot, const char* site);
	// #389 round 5/6: may a bot at `pos` keep `townId` while a verdict is pending? A serviceable town whose
	// temple is within TOWN_PICK_KEEP_MAX tiles and that the reach table allows from `pos`, AND (round 6)
	// either its hunt's town (`huntTownId`) or a town the planner has CONFIRMED from this floor component
	// (a cached route, townPickPlans_). The table alone is not enough: it has no leg-length limit, so it
	// links Krailos' streets to Issavi through a 164-tile same-floor leg the planner cannot make (round 6:
	// Carlos Bybee kept saved town 22 at 399 tiles and was rescued to Issavi). A town that fails this is
	// queued for confirmation (pickBotTown) and the bot gets the straight / fail-safe pick, as on main.
	bool townPickKeepable(const Position& pos, uint32_t townId, uint32_t huntTownId) const;
	// #389: the pick itself. `straight` = the old answer (nearest serviceable temple, Chebyshev). The
	// straight town stays when the table allows it and it is within TOWN_PICK_NEAR tiles. Otherwise the
	// temples the table allows (the straight one included), nearest first, TOWN_PICK_TRIES planner verdicts
	// at most: the lowest routed estimate wins, straight-line order breaking ties (round 5: the straight
	// town competes too). Another town wins only when the planner POSITIVELY routes to it (round 4: fail
	// safe); nothing routed = straight. A verdict still
	// unknown sets *pendingOut and returns straight. Planning targets the town's anchor (townPickAnchor).
	// `planGuid` = 0: cached verdicts only; a bot guid queues missing ones; TOWN_PICK_ADMIN_GUID plans now.
	uint32_t townPickCore(const Position& pos, uint32_t planGuid, uint32_t& straight, const char*& why, int32_t* estOut = nullptr,
		bool* pendingOut = nullptr);
	// #389 round 5: where a town pick plans to: the town's authored temple POI (city_pois.csv), which is the
	// street outside the temple where the temple is a floor off (Ankrahmun: (33197,32851,7) for the z8
	// temple; the last hop into a temple is trivial and was the one past the planner's settle cap), else the
	// towns.xml temple.
	Position townPickAnchor(uint32_t townId, const Position& temple) const;
	// #389: the planner's verdict on (floor component of `from`, town): the route's Chebyshev hop-chain
	// estimate, -1 = no route, -2 = unknown. Round 5: a bot never plans in its own tick; a missing verdict is
	// queued (TOWN_PICK_QUEUE_MAX, one entry per pair) and townPickJobTick runs ONE queued search at a time
	// in slices of TOWN_PICK_SLICE_MS per engine tick (resumable, like the admin jobs), with the settle cap
	// TOWN_PICK_MAX_SETTLES and no negative cache, as an admin call (forGuid 0: no just-used portal, no
	// level doors, no blacklist). Only a clean "no" is cached as NO (lastZPlanCleanFail_: not a deadline,
	// not the settle cap); a cap or slice-limit miss is cached as unknown for TOWN_PICK_UNKNOWN_TTL_MS.
	// TOWN_PICK_ADMIN_GUID plans synchronously (`/cavebot townpick x,y,z`).
	int32_t townPickPlanVerdict(int64_t comp, uint32_t townId, const Position& from, const Position& temple, uint32_t planGuid);
	// #389 round 5: one slice of the queued town-pick search (bot_tick.cpp; called from tick() when no
	// admin nav job runs). Free when nothing is queued.
	void townPickJobTick();
	void townPickJobReset(const char* why);
	static constexpr uint32_t TOWN_PICK_ADMIN_GUID = UINT32_MAX;
	// #389: the town-reach table (bot_zgraph.cpp). Portals are DIRECTED edges between floor components;
	// a reverse flood from each town's temple (and its anchor) marks every component that can walk there.
	// Built after every oracle build. Bit t = town t (< 64). Missing table / unlabelled tile = all ones.
	void buildZTownReach();
	uint64_t zTownReachMask(const Position& from, int64_t& compOut) const;
	// #389: `/cavebot townpick [on|off|x,y,z]` (bot_tick.cpp).
	std::string townPickCommand(const std::string& arg);
	static constexpr int32_t TOWN_PICK_NEAR = 120;          // a table-allowed temple this close needs no planner
	static constexpr int TOWN_PICK_TRIES = 3;               // far temples planned per pick, at most
	static constexpr int64_t TOWN_PICK_PLAN_TTL_MS = 1800000; // a cached verdict is re-asked after 30 min
	static constexpr size_t TOWN_PICK_PLAN_CACHE_MAX = 20000;
	static constexpr int32_t TOWN_PICK_KEEP_MAX = 400;       // round 5: a kept town's temple within this many tiles
	static constexpr int64_t TOWN_PICK_SLICE_MS = 3;         // round 5: town-pick search work per engine tick
	static constexpr uint32_t TOWN_PICK_MAX_SLICES = 400;    // ... per search (~1.2 s of work over ~40 s), then unknown
	static constexpr uint32_t TOWN_PICK_MAX_SETTLES = 12288; // ... settle cap (the default 4096 stopped Arator -> Ankrahmun)
	static constexpr size_t TOWN_PICK_QUEUE_MAX = 64;
	static constexpr int64_t TOWN_PICK_QUEUED_TTL_MS = 120000;  // a queued pair not served in 2 min may be queued again
	static constexpr int64_t TOWN_PICK_UNKNOWN_TTL_MS = 600000; // a cap / slice-limit miss is not re-planned for 10 min
	static constexpr int32_t TOWN_PICK_EST_QUEUED = -3;      // townPickPlans_ entry: queued or being planned
	static constexpr int32_t TOWN_PICK_EST_UNKNOWN = -4;     // ... the planner could not decide (cap, slice limit)
	std::vector<uint64_t> zTownReach_;   // floor component -> town bits
	uint32_t zTownReachTowns_ = 0;       // towns flooded into it (log/status)
	uint64_t zTownReachUnflooded_ = 0;   // towns whose temple has no label: never ruled out
	struct TownPickPlan {
		int32_t est = -1; // the planned route's Chebyshev hop-chain length; -1 = no route; QUEUED / UNKNOWN
		int64_t atMs = 0;
		// #410: the verdict is cached per (component, town) but `est` was measured from the FIRST requester's
		// tile; a big component (the Ankrahmun desert) then handed every other tile that origin's number
		// (Port Hope 292 from a tile 379 tiles away; the route from there is 404). `entry` = the plan's
		// first portal (the target when it has no hop) and `tail` = est minus the walk to it, so estFrom()
		// re-bases the same chain on the asking tile.
		Position entry {};
		int32_t tail = 0;
		int32_t estFrom(const Position& p) const {
			return est < 0 ? est : botnav::zCheb(p, entry) + tail;
		}
	};
	std::unordered_map<uint64_t, TownPickPlan> townPickPlans_; // (component << 8 | town) -> verdict
	struct TownPickReq {
		uint64_t key = 0;
		Position from;
		Position to;
	};
	std::deque<TownPickReq> townPickQueue_;
	struct TownPickJob {
		bool active = false;
		TownPickReq req;
		uint32_t slices = 0;
		int64_t startMs = 0;
		std::pair<const void*, size_t> graphTag { nullptr, 0 };
		// Round 6: the search's two end floods are built in their own slices (phase 0: from, 1: to) and
		// pinned in zReachCache_ before every search slice, so no search slice pays a cold end flood (one
		// 18.5 ms slice live). phase 2 = searching.
		uint8_t phase = 0;
		ZStepPtr fromField;
		ZStepPtr toField;
	};
	TownPickJob townPickJob_;
	botnav::ZPlanResume townPickResume_;   // the queued search's Dijkstra state between slices
	botnav::ZPlanScratch townPickScratch_; // ... and the adjacency kernel's
	bool townPickOff_ = false; // admin A/B (`/cavebot townpick off`): straight-line picks only, not persisted
	struct TownPickStats {
		uint32_t picks = 0;     // pickBotTown calls
		uint32_t hunt = 0;      // ... answered with the hunt's town over a different straight pick
		uint32_t event = 0;     // ... answered with an event site's town (bot inside the site region)
		uint32_t reach = 0;     // ... answered with another town than the straight one by reachability
		uint32_t noAlt = 0;     // straight ruled out by the table and no temple allowed (kept straight)
		uint32_t failSafe = 0;  // straight kept because no other town was positively routed
		uint32_t kept = 0;      // pending: the bot's current town kept (townPickKeepable)
		uint32_t keepRefused = 0; // round 5: pending, but the current town failed townPickKeepable -> straight
		uint32_t queued = 0;    // round 5: pairs queued for a search
		uint32_t queueFull = 0; // round 5: ... not queued, the queue was full
		uint32_t waiting = 0;   // round 5: verdicts asked while their pair was queued / being planned
		uint32_t plans = 0;     // searches finished (queued ones + admin)
		uint32_t planNo = 0;    // ... clean "no route"
		uint32_t capMiss = 0;   // round 5: ... stopped by the settle cap or the slice limit (cached unknown)
		uint32_t unclean = 0;   // ... "no"s that are not a verdict for every bot (not cached)
		uint32_t slices = 0;    // round 5: search slices run
		uint32_t maxSliceUs = 0; // round 5: the longest slice
		uint32_t switched = 0;  // bot.townId changes made by pickBotTown's callers
		uint32_t logged = 0;    // [TOWN_PICK] lines
		uint32_t slowSlices = 0; // round 6: slices over TOWN_PICK_SLOW_SLICE_US (logged, 1 per min)
		uint32_t skippedBusy = 0; // round 6: ticks the search skipped because the tick body was already long
		uint32_t rebased = 0;   // #410: cached verdicts re-based on the asking tile that moved by >= 20 tiles
		uint32_t rebasedMax = 0; // ... the largest such shift
	};
	TownPickStats townPick5m_;
	int64_t townPickSlowLogMs_ = 0;
	static constexpr uint32_t TOWN_PICK_SLOW_SLICE_US = 5000;
	static constexpr int64_t TOWN_PICK_BUSY_TICK_MS = 15; // round 6: no slice when the tick body already took this
	int64_t townPick5mAt_ = 0;
	std::unordered_map<uint32_t, uint64_t> townPickLast_; // guid -> last logged (straight << 32 | chosen)
	void townPickSummaryTick();
	void noteTownSwitch() {
		townPick5m_.switched++;
	}
	// #171: a town with at least one authored POI (city_pois.csv). Every reroll bin keys off the
	// town's POIs, routes or boats, and all three exist only for these towns.
	bool isServiceableTown(uint32_t townId) const;
	// #171: Chebyshev XY distance from `pos` to the temple of the nearest serviceable town.
	int32_t distToNearestServiceableTemple(const Position& pos) const;
	// #171: a bot rerolling far from every serviceable town (or holding a data-less townId) is
	// brought home -- a walk along a recovery route when awake, a snap to its temple when
	// hibernated. Returns true when the bot's tick is taken (route started / rescue pending).
	bool recoverStrandedBot(BotState& bot, const char* why);
	bool isStrandedStart(const Position& pos) const; // #29 (crystal): bootWarmStart forces a stranded DB tile
	// #250: a member leaving an autonomous party (dissolve, its own exit, or a party lost to a
	// restart) is sent home when it stands outside every town -- a rescue teleport when awake, a
	// snap to its temple when hibernated. No-op in a PZ / near a temple. Logs [PARTY_HOME].
	void sendExPartyMemberHome(BotState& m, uint32_t partyHuntId, const char* reason);
	// #240: a bot in PREPARING for a hunt in ANOTHER town, far from the hunt's first leg, travels to
	// the hunt's town first (pendingHuntAfterTravel) -- the live twin of tryStartHunt's startTravel.
	// One shot per (bot, script). True when the travel was started. Logs [HUNT_TOWN_TRAVEL].
	bool redirectHuntToScriptTown(BotState& bot, const char* site);
	// #264: a hunt in another town is reached by boat/carpet only when both towns have one --
	// without a source dock startTravel falls back to findNearestRecoveryRoute (which swaps the
	// hunt for a recovery script), without a landing there is nowhere to arrive. Shared by the
	// virtual solo and party starts so the two cannot drift.
	bool huntTownTravelPossible(uint32_t fromTown, const HuntScript& script);
	// #171: the tile a bot is about to dwell on is outside PZ and a hostile monster is in view.
	std::shared_ptr<Monster> dwellSpotThreat(const BotState& bot) const;
	// #171: if the dwell spot is unsafe, walk to a POI instead. True when a walk was started.
	bool avoidUnsafeDwell(BotState& bot, const char* reason);
	void beginPoiWalk(BotState& bot, const BotPOI* poi);
	// #171: IDLE/DWELLING/TRAVELING monster self-defense (the fishing defense, generalised). Never writes
	// bot.state. Returns true while it owns the tick.
	bool tickIdleDefense(BotState& bot);
	void clearIdleDefense(BotState& bot, const char* reason);
	void dropIdleDefense(uint32_t guid);
	// Sync bot.townId to findNearestTown(bot.currentPos). No-op if detection fails
	// or already matches. Used at every site where currentPos changes without an
	// accompanying townId update (admin teleport, activateBot, restore, periodic
	// safety-net). See §54.5 in BOT_SYSTEM_DOCS for the desync bug this fixes.
	void syncTownIdToPos(BotState& bot);

	// Cast Chat debug logging — sends to cast viewers
	void castLog(BotState& bot, const std::string& msg);
	void castLogError(BotState& bot, const std::string& msg); // red text for failures
	std::string buildStatusDetail(BotState& bot); // build status string for heartbeat/look
	void logHeartbeat(BotState& bot); // periodic 60s status summary

	// Debug stream — heartbeat snapshot + event log for one bot (toggled via "debug on")
	void dbgEmitHeartbeat(BotState& bot, BotDebugCfg& cfg);
	void dbgEmitEvent(const BotState& bot, BotDebugCfg* cfg,
		const std::string& kind, const std::string& fields);
	std::string dbgRenderGrid(const BotState& bot);
	void dbgEmitMobList(const BotState& bot);
	// Spell-impact tracking
	std::vector<Position> dbgComputeAoeTiles(const Position& botPos, AoeAreaType areaType,
		Direction dir, int32_t areaSize, int32_t innerSize = 0);
	// Spell-aware overlay (uses matrix lookup when bound — accurate per parsed Lua arrays)
	std::vector<Position> dbgComputeAoeTiles(const Position& botPos, const ResolvedSpell& spell,
		Direction dir);
	void dbgRecordPreCast(BotState& bot, const std::string& descriptor,
		const std::vector<Position>& areaTiles);
	void dbgEmitPostCastIfDue(BotState& bot);
	std::string dbgHandleCommand(BotState* bot, const std::string& rest); // "debug ..." verb dispatch

	// BOT_TEST_HARNESS Phase 2 audit stream (bot_debug.cpp). auditTick runs once per engine tick
	// on the dispatcher: refreshes the cached kind mask from the sink, runs the per-watched-bot
	// state diff / oscillation detector / probe, the census, then flushes s_audBuf.
	void auditTick();
	void auditRefreshCache(uint32_t gen);
	void auditResolveWatch(int64_t nowMs);
	void auditVisit(BotState& bot, int64_t nowMs, bool probe);
	void auditProbe(BotState& bot, BotAuditBotState& w, int64_t nowMs);
	void auditCensus(int64_t nowMs);
	void auditWakeFirstAct(BotState& bot);
	const BotState* auditBotByGuid(uint32_t guid) const;
	std::string auditCommand(const std::string& args); // `/cavebot audit ...`

	// Party system (Phase 9) — human-led party follow
	void doParty(BotState& bot);
	void doPartyFollow(BotState& bot);  // renamed from old doParty body
	void doPartyHealing(BotState& bot, const std::shared_ptr<Party>& party,
		const std::shared_ptr<Player>& leader);
	// minLevelOverride/maxLevelOverride: 0,0 keeps the derived playerLevel*2/3..*3/2 window;
	// non-zero comes from the /party [min,max] argument. preferActive demotes never-logged-in
	// (!active) candidates from FIRST choice to LAST — human-led recruitment consumes
	// already-logged-in bots first so a party does not ratchet the population upward, while
	// tier-1 stays available as the overflow pool a large quest party needs.
	std::vector<uint32_t> findBotsForParty(uint8_t baseVocId, uint32_t playerLevel,
		uint32_t count, const std::unordered_set<uint32_t>& excludeGuids,
		uint32_t minLevelOverride = 0, uint32_t maxLevelOverride = 0,
		bool preferActive = false, bool hibernatedOnly = false,
		const Position* nearPos = nullptr);  // #451: rank by distance to this tile within a tier

	// ROUND2 E: shared by BOTH formation paths (live tryStartPartyHunt and virtual
	// virtualTryStartPartyHunt). The recruitment shape and the election order live here exactly
	// once so the live and virtual twins cannot drift — a divergence there ships a feature that
	// looks implemented while being inert for the ~95% of parties that form hibernated.
	struct PartyRoster {
		uint32_t ek = 0, ed = 0, ms = 0, rp = 0, mk = 0; // #197: mk = the optional 5th (monk) slot
		uint32_t target = 0; // #239: rolled party size incl. the initiator (telemetry: rolled vs achieved)
		uint32_t slotFor(uint8_t baseVoc) const {
			switch (baseVoc) { case 4: return ek; case 2: return ed; case 1: return ms; case 3: return rp; case BOT_BASE_VOC_MONK: return mk; }
			return 0;
		}
		size_t supportCount(uint32_t leaderGuid) const {
			size_t n = 0;
			for (uint32_t g : { ek, ed, ms, rp, mk }) { if (g != 0 && g != leaderGuid) n++; }
			return n;
		}
	};
	// #239: rolls a target size uniformly in [2,5] ([2,4] without the monk slot) and recruits at most
	// one candidate per base vocation OTHER than the initiator's, in random vocation order; a vocation
	// with no candidate yields to the next. fullRoster (admin-forced formation) recruits every other
	// vocation, as before. Level window is the INITIATOR's: it is the only level known before the
	// leader is elected, and it keeps the whole roster mutually level-compatible whoever wins.
	// hibernatedOnly (#263): the virtual formation recruits no awake bot. An awake support of a
	// party whose leader stays hibernated has nobody to follow -- it left on its first live tick, so
	// at boot (most bots still awake) parties materialized short of the size they formed with.
	PartyRoster recruitPartyRoster(const BotState& initiator, int32_t initLevel, bool fullRoster,
		size_t* bestEd = nullptr, size_t* bestMs = nullptr, size_t* bestRp = nullptr, size_t* bestMk = nullptr,
		bool hibernatedOnly = false);
	// EK > MK > RP > initiator (#197). Returns a guid that is always present in the roster or the initiator.
	uint32_t electPartyLeader(const PartyRoster& roster, uint32_t initiatorGuid);
	bool activateBotForParty(uint32_t guid, uint32_t leaderCreatureId, const Position& summonPos);
	void exitPartyMode(BotState& bot);

	// ---- BOT_PARTY_INVITE_RENDEZVOUS ----
	// Shared teardown: everything setupSupport does to free a bot from whatever it was doing
	// (hunt reservation + spawn group, AdvStone, fishing, house visit, ice fishing, travel
	// triplet, walk state, attacked creature). Extracted so the invite path, the assembly
	// deadline teardown, and the reclaim-to-inactive routing cannot drift apart.
	void releasePartyMemberActivity(BotState& bot, const char* reason);

	// Invite detection + acceptance (bot_party.cpp).
	void tickPartyInvites(int64_t nowMs);
	void onBotInvited(BotState& bot, const std::shared_ptr<Player>& inviter,
		const std::shared_ptr<Party>& party);
	bool acceptPartyInvite(BotState& bot, const std::shared_ptr<Player>& inviter,
		const std::shared_ptr<Party>& party);
	void declinePartyInvite(BotState& bot, const std::shared_ptr<Party>& party, const char* reason);

	// ---- #91 bot command verbs (bot_verb.cpp) ----
	// `_global verb <pm:<guid>|party|opcode> <speakerCreatureId> <text>` entry; the PM hook
	// (onPlayerPmToBot) calls handleVerb directly. Returns true when `text` was a verb (handled,
	// even if refused), false when it is ordinary chat. jsonOut (opcode only) gets the result.
	std::string verbCommand(const std::string& args);
	bool handleVerb(const std::string& src, const std::shared_ptr<Player>& speaker, uint32_t pmBotGuid,
		const std::string& text, std::string* jsonOut);
	std::string verbStateJson(const std::shared_ptr<Player>& speaker);
	// Applied each doPartyFollow tick before the default targeting; true = the order consumed the tick.
	bool applyPartyOrder(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Party>& party,
		const std::shared_ptr<Player>& leader, int32_t leaderDist,
		const std::function<void(const std::shared_ptr<Creature>&)>& syncSecure);
	// The human-led follow walk (teleport on z-change / too far, else path to the leader).
	void partyFollowMove(BotState& bot, const std::shared_ptr<Player>& player,
		const std::shared_ptr<Player>& leader, int32_t leaderDist, int32_t followDist);
	bool tryHealFriend(BotState& bot, const std::shared_ptr<Player>& player,
		const std::shared_ptr<Player>& target, const char* why, std::string* failReason);

	// Assembly supervisor + enrolment (bot_party.cpp).
	void tickPartyAssembly(int64_t nowMs);
	// Drives an assembling member's walk from INSIDE its own per-tick pass, mirroring
	// handleGangStaging. Returns true = consumed the tick, so no other IDLE behaviour runs.
	bool handleAssemblyStaging(BotState& bot);
	uint32_t enrollHumanLedMember(BotState& bot, const std::shared_ptr<Player>& leader);
	bool assemblyActiveForPartyHunt(uint32_t partyHuntId) const;
	void dropAssemblyMember(uint32_t guid, const char* reason);
	RvPhase pickAssemblyEntryPhase(const BotState& bot, uint32_t anchorTownId) const;
	// Off-screen staging tile near `anchor` for a member that is too far to walk. Returns an
	// invalid position (x==0) when nothing off-screen and safe could be found.
	// #194: the tile must also be A*-reachable from it to the anchor within ASSEMBLY_STAGE_MAX_PATH.
	Position chooseAssemblyStagingPos(BotState& bot, const Position& anchor, const char* site = "other");
	// #194: engine-A* path length from `from` to within 1 tile of `to` for this bot (-1 = no path).
	int32_t assemblyPathLen(BotState& bot, const Position& from, const Position& to);
	// Decides a member's approach and performs the staging teleport if one is warranted. Single
	// entry point so enrolment, the FINISHING transition and the death-rejoin cannot diverge.
	void beginAssemblyApproach(BotState& bot, const PartyAssembly& asmb, RvMember& m);
	void failAssemblyMemberToTeleport(BotState& bot, const Position& anchor, const char* reason);
	// #296: a party rendezvous that moves a bot (the elected leader to its initiator, a member staged or
	// teleported to its anchor, the formation / summon placement, a force-cleared holder sent to its temple)
	// carries the bot's town with it, as a journey's arrival does. #318 did this for the elected leader only.
	// [PARTY_TOWN] site= when the town changed. bot_party.cpp.
	void partyMoveFollowTown(BotState& bot, const Position& from, const char* site);

	// Autonomous party hunt system (Phase 10)
	bool tryStartPartyHunt(BotState& bot, int32_t forceScriptId = 0);
	// ROUND2 E: formation once the leader is elected and the roster recruited (see tryStartPartyHunt).
	// BOT_PARTY_LEAK_FIX: Canary Party lifetime = AWAKE party lifetime.
	// BOT_PARTY_CAP: may a new party of `prospectiveMembers` bots form right now? #239: size-neutral —
	// tested against the largest rollable size, so the cap never selects for small rosters.
	bool partyCapAllows(uint32_t prospectiveMembers, const char* path);
	void dematerializeCanaryParty(uint32_t partyHuntId, const char* reason);
	std::shared_ptr<Player> resolveBotPlayer(uint32_t guid);
	bool reclaimStaleCanaryParty(uint32_t guid, const char* site);
	void sweepStaleCanaryParties();
	bool formPartyWithLeader(BotState& leader, const std::shared_ptr<Player>& leaderPlayer,
		const PartyRoster& roster, uint32_t initiatorGuid, int32_t forceScriptId,
		size_t rosterBestEd, size_t rosterBestMs, size_t rosterBestRp);
	void dissolvePartyHunt(uint32_t partyHuntId, const std::string& reason);
	// #193 team return (see PartyReturnRec). Begin is idempotent per party.
	void partyReturnBegin(BotState& leader, const char* via, bool isVirtual);
	void partyReturnNoteArrivals(BotState& leader, bool isVirtual);
	bool partyReturnMayDisband(BotState& leader);
	void partyReturnLogDisband(uint32_t partyHuntId, const std::string& reason, bool isVirtual);
	bool partyReturnActive(const BotState& bot) const {
		return bot.partyHuntId > 0 && s_partyReturn.count(bot.partyHuntId) > 0;
	}
	// sendHome=false: the caller is tearing the bot down (forceDeactivateBot) -- no #250 send-home.
	// reason (#263): logged as [PARTY_EXIT] for a support and counted in [PARTY_EXIT_SUM].
	void exitPartyHuntMode(BotState& bot, bool sendHome = true, const char* reason = "unspecified");
	// #263: a support whose leader is hibernated co-wakes it; true = keep the support in the party
	// this tick (woken, or holding while a refused co-wake is retried).
	bool partyCoWakeHibernatedLeader(BotState& bot, BotState& leaderBot, uint32_t partyHuntId);
	void partyExitSummaryTick();
	void doPartyHunt(BotState& bot);
	void doPartyHuntHealer(BotState& bot, BotState* leaderBot);
	void doPartyHuntDpsMage(BotState& bot, BotState* leaderBot);
	void doPartyHuntDpsRanged(BotState& bot, BotState* leaderBot);
	// #197: monk support — melee on the leader's target, utevo mas sio, exura tio sio when no
	// healer is near, uteta tio on the leader, Focus Serenity on a big pull (bot_monk.cpp).
	void doPartyHuntMonk(BotState& bot, BotState* leaderBot);
	// #197 `/cavebot <bot> gear|monk` (bot_monk.cpp): one machine-checkable line each.
	std::string describeBotGear(BotState& bot);
	std::string describeMonk(BotState& bot);
	// #197 test verb `monkdrill <n> [secs]|stop` + its heal-slot driver (bot_monk.cpp).
	std::string monkDrillCommand(BotState& bot, const std::string& args);
	void tickMonkDrill(BotState& bot);
	void followPartyHuntLeader(BotState& bot, const std::shared_ptr<Player>& leader, BotState* leaderBot);
	bool tryPartyMemberSpread(BotState& bot, const Position& leaderPos, int32_t keepDist);
	bool tryPartyAoeReposition(BotState& bot, BotState* leaderBot);
	// exeta res only when an adjacent monster targets someone else, within attackManaOk.
	void tryCastChallenge(BotState& bot, const char* logTag = "PARTY_HUNT");
	bool tryNaturesEmbrace(BotState& bot, const std::shared_ptr<Player>& target, const char* why); // #358 ED
	// Mana shield in a fight (party EDs; any mage), only when it saves the bot: see
	// mageShieldHelps. Outside a fight trySupportSpell casts it like any other support spell.
	bool tryCastUtamoVita(BotState& bot, const char* why = "party");
	static bool isInFight(const BotState& bot, const std::shared_ptr<Player>& player);
	static bool mageShieldHelps(const std::shared_ptr<Player>& player);
	// #515: healer walks to a tile with sight of (and <= 4 tiles from) the member it must heal
	void healerSeekSight(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Player>& target, int32_t targetHpPct);
	// The shield is there to survive strong hits, so a sorcerer/druid raises it in a fight at
	// or below this HP% and only with more than this mana. With little mana it would break at once.
	static constexpr int32_t MAGE_SHIELD_HP_PCT = 50;
	static constexpr int32_t MAGE_SHIELD_MIN_MANA_PCT = 40;
	int32_t getPartyHuntKeepDistance(const BotState& bot, BotState* leaderBot) const;

	// BOT_PARTY_TRAIL_FOLLOW (implementation_plans/BOT_PARTY_TRAIL_FOLLOW.md)
	void recordLeaderTrails(int64_t nowMs); // tick-top: sample every wanted leader's footsteps
	void emitPtrailSummaryIfDue(int64_t nowMs); // unconditional 60s [PTRAIL] telemetry line
	// true = "I moved / am moving this tick" (caller returns, teleport skipped);
	// false = "give up, use the existing teleport". Reached ONLY from the teleport
	// branches of followPartyHuntLeader / doPartyFollow.
	bool tryFollowLeaderTrail(BotState& bot, const std::shared_ptr<Player>& leader);
	// Record-time ZHOP mechanism capture: curated waypoint type wins, else portal graph,
	// else synthetic INFERRED (portalResolved stays false).
	void resolveTrailZHopPortal(uint32_t leaderGuid, TrailNode& node);
	// Replays node's floor transition by seeding s_plannedFc and entering the existing FC
	// machine. Owns only the last mile (<=3 tiles to P starts a session; 3-6 walks in; >6
	// declines).
	TrailZHopResult executeTrailZHop(BotState& bot, const TrailNode& node, uint32_t leaderGuid);
	// Bounded leader wait: true = pause waypoint ADVANCEMENT this tick (doHuntPatrol keeps
	// fighting/luring above the gate). Bot party-hunt leaders only; humans are never held.
	bool partyLeaderShouldHoldForStragglers(BotState& bot);
	bool partyLeaderEntryGate(BotState& bot, size_t wpIdx, size_t wpCount); // #515
	bool tickPartyRetreat(BotState& bot, const HuntScript* script); // #515 round 2

	// Population scheduling
	void doPopulationManagement();
	void doTimeOfDayPopulation(int64_t now); // bot_engine.cpp
	void doBedAwarePopulationLogouts(const std::vector<size_t>& eligibleIndices, const std::vector<size_t>& awakeInView,
		int32_t toDeactivate, int32_t bedPct, int32_t target, int32_t activeCount, uint32_t skippedInView); //
	void updateRoamCurve(int64_t now); // bot_roam.cpp: s_roamCurve + [ROAM_CURVE]

	// Autonomous activity reroll
	void doActivityReroll(BotState& bot);
	// #480: an IDLE bot that has not rerolled for IDLE_STUCK_MS is forced to (see bot_tick.cpp).
	// Returns true when it acted (the caller ends its tick).
	bool checkIdleStuck(BotState& bot);
	// BOT_ACTIVITY_PCT. The short dwell taken when a bin is ineligible or its attempt fails --
	// the mechanism that stops a failure donating its share to a neighbouring bin. Uses
	// botActivityFallbackDwellMin/MaxSec, deliberately shorter than a CHOSEN dwell.
	void rerollFallbackDwell(BotState& bot, const char* reason);
	// Terminal outcomes of one doActivityReroll invocation. Exactly one is recorded per
	// invocation, which is what makes the counters sum to the reroll total.
	enum class ActOutcome : uint8_t {
		Dwell = 0, Poi, PoiFail, Hunt, HuntFail, Party, PartyFail,
		Travel, CityWalk, TravelFail, RoundingTail
	};
	static void recordActOutcome(ActOutcome o) {
		s_actCum[static_cast<size_t>(o)]++;
		s_audLastActOutcome = static_cast<uint8_t>(o); // BOT_TEST_HARNESS: reroll `decide` record
	}
	std::string activityReport() const;
	// Sums TABLE A and complains loudly if it is not 100. Does NOT rescale (that would run
	// numbers the operator never wrote) and does NOT refuse to boot.
	void validateActivityTable(int32_t d, int32_t p, int32_t h, int32_t pa, int32_t t);
	void validatePoiTable();
	void validateHouseTable();
	// " -- TABLE INVALID (sum=NN, must be 100)" or "" -- appended to the botcfg section header.
	std::string activityTableStatusSuffix() const;

	// PZ-blocked roaming (Feature 2): while genuinely pz-locked, mill around non-PZ tiles
	// (turn-in-place / short walks) since depot/temple/boat PZs are unreachable. Returns true
	// if it consumed the tick (caller should not run other idle/dwell logic).
	bool handlePzRoam(BotState& bot);

	// Gang-PK alpha-strike (Feature 1).
	void checkGangJump(BotState& bot);        // initiator scan from doIdle
	bool handleGangStaging(BotState& bot);    // stage->barrier->burst; true = consumed the tick
	void maintainGangBox(BotState& bot);      // surround + escape-tile magic walls (from doPKAttack)
	void gangParalyzeIfFleeing(BotState& bot); // ED-only paralyze on a fleeing victim (from doPKAttack)
	bool pvpPlaceWallAt(BotState& bot, const Position& tile); // place a magic wall on a specific tile
	// #28 squad tactics + #103 exiva chase (bot_combat.cpp).
	bool pvpHandleLostTarget(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& target);
	bool gangTickSession(BotState& bot); // DISENGAGE + FOCUS election; true = bot left the raid
	uint32_t gangFocusOf(uint32_t guid) const;
	// #87 sparring (bot_spar.cpp).
	bool handleSpar(BotState& bot);             // true = consumed the tick
	void checkSparStart(BotState& bot);         // pairing scan from doIdle / doDwelling
	std::string startSpar(BotState& a, BotState& b, bool forced);
	void endSpar(uint32_t guid, const char* reason);
	bool sparEligible(const BotState& bot, bool forced) const;
	bool sparNearDepot(const BotState& bot) const;
	void sparHit(BotState& bot, const std::shared_ptr<Player>& self, const std::shared_ptr<Player>& other, SparPair& pr);
	bool sparHeal(BotState& bot, const std::shared_ptr<Player>& self, const std::shared_ptr<Player>& other, SparPair& pr);
	bool sparSuppressesHealing(const BotState& bot) const;
	void virtualMaybeSpar(BotState& bot); // virtual twin: a depot dwell rolls a simulated spar
	// #99 recovery (bot_recovery.cpp).
	bool fightProgressTick(BotState& bot, const std::shared_ptr<Creature>& target, const char* kind);
	void fightProgressKill(uint32_t guid);
	void fightProgressReset(uint32_t guid);
	void recordBotDeath(BotState& bot, const std::shared_ptr<Player>& player);
	bool isCreatureTypeAvoided(uint32_t guid, const std::string& name) const;
	bool isScriptDeathAvoided(uint32_t guid, const HuntScript& s) const;
	void avoidCreatureType(uint32_t guid, const std::string& name, int64_t untilMs, const char* why);
	// #8: false when neither the auto-attack nor a castable attack spell takes HP off this monster
	// (knight vs Ghost). Logs [IMMUNE_SKIP] (rate-limited per bot) when false. Players: always true.
	bool botCanHurt(BotState& bot, const std::shared_ptr<Player>& player, const std::shared_ptr<Creature>& target,
		const char* site);
	// #8: botCanHurt's damage sources as type bits; the same rules at type level (no live monster).
	// spells=false: the auto-attack part only (botCanHurt's cheap first check, per scanned creature).
	BotHurtProfile botHurtProfile(const BotState& bot, const std::shared_ptr<Player>& player, bool spells = true) const;
	// #8 prevention: false when the profile cannot hurt one of the script's target types (MonsterType
	// immunities + element map). Unknown names count as hurtable. Counts the rejection ([IMMUNE_HUNT]).
	bool scriptTargetsHurtable(const BotHurtProfile& p, const HuntScript& s, bool virt);
	// #406: false when the script's vocation_mask excludes this bot (huntVocMaskAllows). Counts the
	// rejection ([VOC_MASK]). Solo picks; scriptVocFitsParty is the party twin.
	bool scriptVocAllows(const BotState& bot, const HuntScript& s, bool virt);
	// #406: every roster vocation must fit the script (the leader picks only from those).
	bool scriptVocFitsParty(const HuntScript& s, uint32_t vocBits);
	// #508 party team gate (bot_party.cpp): one PartyTeamGate per formation (live + virtual twin).
	struct PartyTeamGate {
		uint32_t members = 0;   // leader included
		int32_t weakest = 0;    // lowest member level (live level, else cachedLevel)
		uint32_t rejects = 0;   // scripts refused by the gate in this formation
		std::string list;       // "id:min/thr" of the refused scripts (capped)
	};
	PartyTeamGate partyTeamGateFor(int32_t leaderLevel, std::initializer_list<uint32_t> supportGuids) const;
	bool partyTeamGateAllows(const HuntScript& s, PartyTeamGate& g);
	void partyTeamGateLog(const PartyTeamGate& g, const BotState& leader, int32_t leaderLevel, const char* site, size_t eligible);
	uint32_t partyRosterVocBits(const BotState& leader, uint32_t ek, uint32_t ed, uint32_t ms, uint32_t rp, uint32_t mk) const;
	// #8 safety net: one failed route-recovery try (bot_waypoint.cpp); immuneBoxExit (hunt phases,
	// after followWaypoints) leaves the hunt once IMMUNE_BOXED_TRIES / IMMUNE_BOXED_MIN_MS are met.
	void immuneBoxNoteTry(BotState& bot, const std::shared_ptr<Player>& player, const char* site);
	bool immuneBoxExit(BotState& bot);
	// #98 / #100 (bot_recovery.cpp).
	bool resupplyStallTick(BotState& bot, const std::shared_ptr<Player>& player); // true = consumed (fallback ran)
	void virtualResupplyStallTick(BotState& bot);
	void oscillationNoteMove(BotState& bot, const std::shared_ptr<Player>& player);
	bool oscillationSkipWaypoint(BotState& bot, const std::shared_ptr<Player>& player, OscTrack& o, size_t idx);
	void emitRecoveryStatsIfDue(int64_t nowMs);

	// #364 A: guids whose persisted row activateBot applied. Its DELETE goes through the bot DB worker,
	// so restoreAllStates can still read that row; a guid in here is not restored a second time.
	std::unordered_set<uint32_t> persistRowAppliedByActivate_;
	// State persistence helpers (used by saveAllStates, restoreAllStates, activateBot, forceDeactivateBot)
	void saveSingleBotState(const BotState& bot);
	void restoreSingleBotState(BotState& bot, std::shared_ptr<DBResult> result);
	// #482: start a fresh-boot bot mid-hunt / mid-dwell (bot_engine.cpp). False = unchanged.
	bool bootWarmStart(BotState& bot, const std::shared_ptr<Player>& player);
	// #283: an Adventurer's Stone trip over a restart (bot_state_persistence.adv_trip).
	bool advTripColumn();
	std::string advTripEncode(const BotState& bot);
	bool advTripResume(BotState& bot, const std::shared_ptr<Player>& player, const std::string& text);
	uint32_t advTripsResumed_ = 0;
	uint32_t advTripsOrphaned_ = 0;
	bool advTripColumnKnown_ = false;
	bool advTripColumn_ = false;

	// Tick frequency check
	bool isTickDue(const BotState& bot) const;

	// PZ-lock check (bot-tracked, since isPzLocked() doesn't work for bots)
	bool isBotPzLocked(const BotState& bot) const;

	// Population scheduling state
	int64_t lastPopulationTick_ = 0;
	// time-of-day curve: the last [BOT_POP] target line (logged on change and every 5 min) and
	// the curve string last reported malformed (reported once per distinct string).
	int32_t popLastLoggedTarget_ = -1;
	int64_t popLastLogMs_ = 0;
	std::string popBadCurveReported_;
	bool schedulerEnabled_ = true;
	int64_t engineStartTime_ = 0;

	// ---- Debug isolation (#124) ----
	// `reload debug,<names>` promises a quiet world: only the pinned debug bots exist and act.
	// The Lua flow used to approximate that by flipping every other bot inactive, but nothing
	// stopped them coming back (the reload's own orphan recovery, the wake paths, party
	// conscription) -- baseline: non-target bots woke, hunted, kited and logged PROCBOT_SLOW.
	// With this flag the ENGINE enforces it: activateBot / wakeBot / activateBotForParty refuse
	// any bot that is not in s_debugPinned, and a 1 s sweep in tick() despawns (true offline,
	// forceDeactivateBot) any non-pinned bot that is active, hibernated or still standing in the
	// world. Set by `/cavebot _global debugisolate on`, which executeReload issues after it has
	// pinned the debug targets; it dies with the engine on every reload, so the Lua flow re-asserts
	// it whenever debug mode survives a reload. Members, not BotState fields: ABI boundary.
	bool debugIsolate_ = false;
	int64_t debugIsolateNextSweepMs_ = 0;
	uint32_t debugIsolateDespawned_ = 0;  // cumulative, for `debugisolate status`
	uint32_t debugIsolateRefused_ = 0;
	std::unordered_map<uint32_t, int64_t> debugIsolateRefuseLogMs_;
	// True when debug isolation forbids `guid` from (re)entering the world. Logs once per guid per
	// 60 s at the refusing call site's name.
	bool debugIsolateRefuses(uint32_t guid, const char* path);
	// Despawn every non-pinned bot that is active, hibernated or in the world. Returns the count.
	// A no-op while nothing is pinned.
	uint32_t debugIsolateSweep(const char* why);
	// Call after removing `guid`'s pin (guid 0 = bulk). Turns isolation OFF (with a warning) when no
	// pinned bot is left; otherwise warns that the sweep is about to despawn the unpinned bot.
	void debugIsolateAfterUnpin(uint32_t guid, const char* why);
	// Isolation OFF, restoring the population scheduler if (and only if) `debugisolate on` was what
	// turned it off. Returns the log line it wrote.
	std::string debugIsolateTurnOff(const char* why);
	bool debugIsolateStoppedScheduler_ = false;

	// Wake-burst stagger: 2026-05-27 — switched from counter+cap (only spread first 10
	// bots) to GUID-based deterministic stagger. Each woken bot picks wakeQuietTicks
	// from (guid * 7) % WAKE_STAGGER_SPREAD_TICKS + WAKE_QUIET_BASE_TICKS, so 200 bots
	// in the same wake burst spread their first AI tick deterministically across the
	// configured window. 30 ticks × 200ms engine tick = 6 second spread, avg 3s.
	uint8_t recentWakeStagger_ = 0;  // legacy counter kept for diagnostics
	static constexpr uint8_t WAKE_QUIET_BASE_TICKS = 3;
	static constexpr uint8_t WAKE_STAGGER_CAP = 10;  // legacy counter cap (unused for stagger now)
	static constexpr uint8_t WAKE_STAGGER_SPREAD_TICKS = 30;  // GUID-stagger spread (30 ticks @ 200ms = 6s)
	// BOT_LIVENESS wake-realism (2026-06-13): proximity-path wakes (walk-by / cast-watch,
	// ≤5 bots/300ms via the Lua proximity loop) use a MUCH shorter quiet window so bots
	// near a viewer start acting in ~200-800ms instead of 0.6-6.4s. The big GUID stagger
	// above is retained for TELEPORT/EXPLICIT mass-wakes (login bursts) where 200 bots
	// would otherwise run first-AI on one dispatcher window (the 5s GAP_SLOW cascade).
	// The small spread (×4) still decorrelates the ≤5 bots in a single proximity tick.
	static constexpr uint8_t WAKE_QUIET_PROX_BASE_TICKS = 1;    // 200ms floor
	static constexpr uint8_t WAKE_QUIET_PROX_SPREAD_TICKS = 4;  // +0..3 ticks → 200-800ms

	// Wake-burst occupancy dedup: tiles reserved by chooseWakePosition in the current
	// wake burst. Cleared by beginWakeBurst() at the start of wakeBotsInRadius and
	// wakeAllHibernatedBots. Defends against the case where two bots in the same burst
	// both pick the same spread tile if their chooseWakePosition calls overlap before
	// either is placed. Sonnet-reviewed: mutable so chooseWakePosition (const) records.
	mutable std::unordered_set<uint64_t> burstReservedTiles_;
	void beginWakeBurst() { burstReservedTiles_.clear(); }

	// PERF_INVESTIGATION_2026-05-24 Phase B (2026-06-01): density-capped wake.
	//
	// Anchor clustering: real players + cast-watched bots within
	// botDensityAnchorClusterRadius tiles of each other merge into a single
	// AnchorCluster at the centroid. Per cluster, three concentric ring counters
	// track how many bots are currently awake within each ring (inner/mid/outer).
	// shouldGateWake checks the bot's currentPos against each cluster's rings
	// innermost-first; if any ring is at cap, the wake is gated.
	//
	// Thread safety: all access from the dispatcher thread (BotEngine::tick,
	// wakeBot, wakeBotsInRadius). No atomic needed.
	//
	// Refresh cadence: top of BotEngine::tick (100ms) and top of wakeBotsInRadius
	// (if cache older than 50ms). Cache lifetime is short enough that player
	// movement (max ~5 tiles/sec) cannot meaningfully invalidate it.
	struct AnchorCluster {
		Position centroid;
		uint32_t anchorCount = 0;
		std::array<uint32_t, 3> counts = {0, 0, 0};  // [inner, mid, outer] currently-awake bot counts
		std::array<uint32_t, 3> peakCounts = {0, 0, 0};  // peak since last [DENSITY] periodic log
		// BOT_AMBIENT_ROAM: the subset of `counts` that is roam-ledgered. A roamer is counted in
		// BOTH arrays, and the organic gate arm subtracts this — that subtraction is what makes
		// the reserve a true addition ("inner 3+3") rather than a redistribution. Attribution is
		// by cluster CENTROID for every array and every gate arm; mixing centroid counting with
		// nearest-raw-anchor gating would index one array under two different partitions.
		std::array<uint32_t, 3> roamCounts = {0, 0, 0};
		// Whether ANY member of this cluster is a roam-eligible anchor, and which one. Recorded at
		// build time from the member list — see the note there for why a radius proxy against the
		// centroid is not equivalent. Roam targets THIS position rather than the global-nearest
		// eligible anchor, so a roamer can never be injected for one cluster and charged to another.
		bool hasRoamAnchor = false;
		Position roamAnchor;
	};
	std::vector<AnchorCluster> currentAnchors_;
	// Raw (unclustered) anchor positions from the same refresh — used by the
	// outerLimitPct=0 hard band rule in shouldGateWake. Centroids are the wrong
	// geometry for an absolute no-wake verdict: per-cluster band checks dead-zone
	// bots standing next to a SECOND player 51-100 tiles from the first, and
	// merged-cluster centroid displacement both over- and under-gates near edge
	// anchors (2026-06-12 adversarial review blocker).
	std::vector<Position> currentAnchorPts_;
	// BOT_AMBIENT_ROAM: the subset of currentAnchorPts_ that ambient roamers may serve.
	//
	// Deliberately a SEPARATE list rather than a filter on the one above. currentAnchorPts_ feeds
	// wouldBeSeenByAnchor and the density cap, and both must keep seeing EVERY anchor: a hunting
	// player is still a pair of eyes, so staging must still avoid their screen even though no
	// roamer should be sent to them. Removing them from the shared list would let roamers pop into
	// view of the very people this suppression exists to leave alone.
	std::vector<Position> roamAnchorPts_;

	// BOT_AMBIENT_ROAM: the COMPLEMENT of the list above — every anchor that is working a spawn
	// right now. Eligibility alone is not enough to keep wanderers out of a spawn, because it only
	// decides which anchor an injection is RAISED FOR. Staging is bounded by the cluster centroid
	// (midRadius = 50) and legs wander freely inside the roam region, so a roamer serving a
	// perfectly eligible anchor can still be placed, or walk, straight into a hunt being worked
	// 40 tiles away — a different failure from the one roamAnchorPts_ prevents, and one that a
	// per-cluster eligibility flag cannot see at all, since the two anchors need not share a
	// cluster. Geometry is therefore enforced separately: no staging tile, and no leg destination,
	// may land within ROAM_SUPPRESS_KEEPOUT of any of these, and a roamer already inside one when
	// a hunt starts is retired out.
	//
	// A STRICT SUBSET of the ineligible anchors, not their complement: a quest walkthrough patrols
	// with the same phase as a spawn but is an authored route through towns and roads, so it stops
	// ATTRACTING wanderers (targeting) without dragging a 30-tile no-roam bubble across a city
	// (geometry). Everywhere else that distinction matters the codebase draws it the same way —
	// see the `!script->isQuest` guards on the two hunt-target name matches.
	std::vector<Position> roamSuppressedPts_;
	// Wider than a viewport (a bot 12 tiles away is still pulling the same monsters) and narrower
	// than the 50-tile cluster radius, so a player standing at the far edge of a hunter's cluster
	// keeps their own wanderers. Not a config key: this is the geometry of a spawn, not an
	// operator preference, and every roam tunable that IS one lives in config.lua already.
	static constexpr int32_t ROAM_SUPPRESS_KEEPOUT = 30;
	bool roamInKeepout(const Position& p) const;

	// ---- #32 placement guards (bot_placeguard.cpp; the tp-room / Dawnport floods in bot_zgraph.cpp) ----
	// A bot must not appear where a real player would not expect another player. One predicate per
	// rule, one entry point (placementRefusal) used by every placement path, each path choosing which
	// rules apply to it (a hunter legitimately wakes in its spawn, so DENSE is a roam-only rule):
	//   BOSS     -- a boss / encounter zone (Lua `Zone("boss.*")` / `"fight.*"`: every BossLever room)
	//               or a room only a map teleport reaches (the `inview tpscan` closed rooms, minus the
	//               Adventurer's Stone hall). Tp rooms count for roam only (PG_TPROOM).
	//   NOLOGOUT -- a TILESTATE_NOLOGOUT tile (arenas, boss and quest areas).
	//   DENSE    -- PLACE_DENSE_MIN+ non-summon monsters within ~PLACE_DENSE_RADIUS on the floor.
	//   DAWNPORT -- the Dawnport islands (towns 1 and 2, flood-filled) for a bot above level 8.
	//   CITY     -- #71 (botAmbientCitiesOnly, default on): an AMBIENT bot (idle/dwelling, roaming) only
	//               appears inside a city area of the Cyclopedia index (src/game/zones/world_areas.hpp,
	//               the Discovery System geometry + city boxes, data/scripts/lib/world_areas.lua). Roam
	//               anchors, staging and legs, idle wakes. Hunters, travellers, quests, events, parties exempt.
	// Telemetry: [PLACE_GUARD] 5-min summary (per path x reason), [ROAM] gated reason counters.
	enum class PlaceWhy : uint8_t { NONE = 0, BOSS, NOLOGOUT, DENSE, DAWNPORT, CITY, COUNT };
	enum class PlacePath : uint8_t { ROAM_ANCHOR = 0, ROAM_STAGE, ROAM_LEG, WAKE, INVIEW, PARTY, TRADE, HUNT, SWEEP, COUNT };
	static constexpr uint8_t PG_BOSS = 1, PG_NOLOGOUT = 2, PG_DENSE = 4, PG_DAWNPORT = 8, PG_TPROOM = 16, PG_CITY = 32;
	static constexpr uint8_t PG_AMBIENT = PG_BOSS | PG_NOLOGOUT | PG_DAWNPORT;  // wake / in-view / party / trade
	static constexpr uint8_t PG_ROAM = PG_AMBIENT | PG_DENSE | PG_TPROOM | PG_CITY; // roam staging + legs
	// #71: config botAmbientCitiesOnly AND the area index built (refreshed by tickPlaceGuard). Off = no CITY refusal.
	bool citiesOnly_ = false;
	// #71: this bot is "ambient" for the city rule (idle/dwelling, no quest/party/gang/event/stone run).
	bool ambientCityRuleApplies(const BotState& bot) const;
	// #71 acceptance audit, counted whatever the key says (so the OFF arm shows what ON removes): every
	// ACCEPTED ambient placement (roam stage, roam leg, idle wake) and whether it is outside a city area.
	struct CityAudit { uint32_t placed = 0, outside = 0; };
	CityAudit cityAudit5m_[static_cast<size_t>(PlacePath::COUNT)] {};
	CityAudit cityAuditTotal_[static_cast<size_t>(PlacePath::COUNT)] {};
	uint32_t roamAnchorsNow_ = 0, roamAnchorsOutsideCityNow_ = 0; // gauge, refreshed per anchor rebuild
	void cityAudit(PlacePath path, const Position& p);
	// #71 idle wander: an ambient bot whose reroll would dwell where it stands OUTSIDE a city (a hunt
	// just ended out in the field, a failed attempt) walks to a POI of its town instead. True = redirected.
	bool avoidOutsideCityDwell(BotState& bot, const char* reason);
	uint32_t cityDwellRedirect5m_ = 0, cityDwellRedirectTotal_ = 0, cityDwellNoPoi5m_ = 0, cityDwellNoPoiTotal_ = 0;
	// #71: dynamic idle spots (boat stroll, NPC visit, fishing) not offered because they are outside a city.
	uint32_t cityPoiRefused5m_ = 0, cityPoiRefusedTotal_ = 0;
	static constexpr uint32_t DAWNPORT_MAX_LEVEL = 8;
	static constexpr int32_t PLACE_DENSE_RADIUS = 7;
	static constexpr uint32_t PLACE_DENSE_MIN = 3;
	static constexpr int64_t PLACE_DENSE_TTL_MS = 3000;
	static constexpr int64_t PLACE_ANCHOR_DENSE_HOLD_MS = 60000; // a hunting player stays "dense" this long
	// `bot` may be null (a bot-independent question: DAWNPORT then never refuses).
	PlaceWhy placementRefusal(const BotState* bot, const Position& p, uint8_t rules);
	// placementRefusal + one count for (path, reason) when it refuses.
	bool placeGuardRefuses(const BotState* bot, const Position& p, PlacePath path, uint8_t rules);
	void placeGuardCount(PlacePath path, PlaceWhy why, uint32_t n = 1) {
		if (why != PlaceWhy::NONE) placeGuard5m_[static_cast<size_t>(path)][static_cast<size_t>(why)] += n;
	}
	// One placement ATTEMPT that tests many tiles (a ring, a flood, a region) counts each reason once,
	// not once per tile, so the 5-min numbers read as "attempts the guard changed".
	struct PlaceTally {
		BotEngine* e;
		PlacePath path;
		uint8_t seen = 0;
		PlaceTally(BotEngine* eng, PlacePath pa) : e(eng), path(pa) { }
		PlaceTally(const PlaceTally&) = delete;
		PlaceTally& operator=(const PlaceTally&) = delete;
		bool refuses(const BotState* b, const Position& p, uint8_t rules) {
			if (rules == 0) return false;
			const PlaceWhy w = e->placementRefusal(b, p, rules);
			if (w == PlaceWhy::NONE) return false;
			seen |= static_cast<uint8_t>(1u << static_cast<uint8_t>(w));
			return true;
		}
		~PlaceTally() {
			for (uint8_t w = 1; w < static_cast<uint8_t>(PlaceWhy::COUNT); ++w) {
				if (seen & (1u << w)) e->placeGuardCount(path, static_cast<PlaceWhy>(w));
			}
		}
	};
	// The ambient rules for this bot's wake landing: a quest walkthrough is exempt from BOSS/NOLOGOUT, a hunter from NOLOGOUT
	// (its authored route goes through such areas on purpose); everybody gets DAWNPORT.
	uint8_t wakePlaceRules(const BotState& bot) const;
	std::unordered_map<uint32_t, uint8_t> anchorLastWhy_; // player id -> last refusal (transition log)
	static const char* placeWhyName(PlaceWhy w);
	static const char* placePathName(PlacePath p);
	bool isBossZonePos(const Position& p);
	bool isTpRoomPos(const Position& p) const { return !tpRoomTiles_.empty() && tpRoomTiles_.count(botTileKey(p)) != 0; }
	bool isDawnportPos(const Position& p) const;
	bool isDenseSpawnPos(const Position& p);
	// Anchor eligibility (refreshAnchorsIfStale): why this real player must not be a roam anchor.
	PlaceWhy roamAnchorRefusal(uint32_t playerId, const Position& p);
	void tickPlaceGuard(int64_t nowMs);
	std::string placeGuardCommand(const std::string& args);
	void rebuildBossZoneIndex();
	// bot_zgraph.cpp: incremental build (time-sliced) of the tp-room tile set; true = finished.
	bool stepTpRoomBuild(uint64_t budgetUs);
	// bot_zgraph.cpp: flood the Dawnport islands from the town 1/2 temples (non-teleport portals only).
	void buildDawnportRegion();
	uint32_t placeGuard5m_[static_cast<size_t>(PlacePath::COUNT)][static_cast<size_t>(PlaceWhy::COUNT)] {};
	std::unordered_set<uint64_t> bossZoneTiles_;
	size_t bossZoneCount_ = SIZE_MAX;      // zones seen at the last index build (SIZE_MAX = never built)
	int64_t bossZoneCheckMs_ = 0;
	std::unordered_set<uint64_t> tpRoomTiles_;
	struct TpRoomBuild { bool started = false, done = false; size_t next = 0; size_t rooms = 0; uint64_t us = 0;
		std::vector<Position> landings; std::unordered_set<uint64_t> covered; };
	TpRoomBuild tpRoomBuild_;
	// Dawnport: a bitmap over a fixed box (16 floors), empty until buildDawnportRegion ran.
	static constexpr int32_t DP_BOX_X0 = 31800, DP_BOX_Y0 = 31650, DP_BOX_W = 500, DP_BOX_H = 500;
	std::vector<uint64_t> dawnportBits_;
	uint32_t dawnportTiles_ = 0;
	struct DenseCell { int64_t untilMs = 0; bool dense = false; };
	std::unordered_map<uint64_t, DenseCell> denseCache_;
	std::unordered_map<uint32_t, int64_t> anchorDenseUntil_; // player id -> hold
	uint32_t denseComputes5m_ = 0;
	uint64_t denseUs5m_ = 0;
	uint32_t anchorRefusedNow_[static_cast<size_t>(PlaceWhy::COUNT)] {}; // gauge, refreshed per anchor rebuild
	uint32_t dawnportEvicted5m_ = 0;
	int64_t placeGuardSummaryMs_ = 0;
	int64_t placeGuardSweepMs_ = 0;
	// Live gauge, refreshed every anchor rebuild, NOT a running total: a suppressed anchor is
	// skipped silently on every one of the ten ticks a second it exists, so a counter would report
	// the duration of one hunt as thousands of events. Same lesson as the z-planner deferral
	// telemetry (4e33a49d2) — report what is true now.
	uint32_t roamSuppressedNow_ = 0;

	// Positions of hunt-flagged players who are OUT of town. The roam suppression stops wanderers
	// arriving; this stops the engine steering HUNTERS at them, which it otherwise actively does —
	// the hunt selector weights candidate spawns by proximity to anchors, so a claimed player is a
	// magnet by default. Players only; a patrolling bot already holds its spawn through
	// activeHunts_ and needs no repulsion.
	std::vector<Position> huntRepelPts_;
	// Radius around such a player inside which a spawn stops being offered. Matches the density
	// cap's mid ring, i.e. roughly "the neighbourhood you can see trouble coming from".
	static constexpr int32_t HUNT_REPEL_TILES = 50;
	bool isScriptHuntRepelled(const HuntScript& s) const;
	// Repel telemetry. Without it an inert gate is indistinguishable from a gate with nothing to
	// do — which is exactly how the clear-after-populate bug survived both writing and a first
	// review, until someone read the execution order. Reported in the 60s [ROAM] summary.
	mutable uint32_t huntRepelEvaluated_ = 0, huntRepelRejected_ = 0;
	// Peak repel-point count over the reporting window. `pts` alone is instantaneous while eval and
	// rejected accumulate, so a window could legitimately print "pts=0 eval=1862" — the gate ran
	// 1862 times and the flag then lapsed before the line was emitted. That reads as a
	// contradiction, which is the last thing this particular counter should read as.
	uint32_t huntRepelPtsPeak_ = 0;
	int64_t anchorsRefreshedAt_ = 0;
	void refreshAnchorsIfStale(int64_t maxAgeMs);
	bool shouldGateWake(uint32_t guid);

	// Data
	std::vector<BotState> bots_;
	std::unordered_map<uint32_t, size_t> guidToIndex_; // guid -> index in bots_
	std::unordered_map<uint32_t, std::shared_ptr<Player>> dyingBots_; // guid -> player ref during death pause

	// Hibernation pool: keeps the Player object alive while the bot is hibernated, so
	// wakeBot doesn't need a synchronous DB load (the bottleneck causing map-lag during
	// player-traversal wake bursts). Player is unlinked from g_game().getPlayers() and
	// from the world map, but its in-memory state (inventory, stats, conditions, etc.)
	// is preserved. ~5MB/bot × 200 = ~1GB extra RAM steady-state.
	std::unordered_map<uint32_t, std::shared_ptr<Player>> hibernationPool_;

	// Hunt data (loaded from MySQL at startup)
	std::vector<HuntScript> huntScripts_;
	std::unordered_map<uint32_t, uint32_t> activeHunts_;  // scriptId -> botGuid
	std::unordered_map<std::string, uint32_t> activeSpawnGroups_; // spawnGroup -> botGuid

	// Player spawn-claim (in-memory only; lost on /cavebot reload + restart — by design).
	// A real player standing in a hunt spawn can claim it: kicks the bot reserving it and
	// blocks bot assignment of that script (and its spawnGroup) for 1h. See isScriptPlayerClaimed.
	struct PlayerSpawnClaim {
		uint32_t guid = 0;          // owner player guid (stable; NOT the transient creature id)
		std::string ownerName;      // cached for messages/listing
		uint32_t scriptId = 0;
		std::string spawnGroup;     // may be empty
		int64_t expiresAt = 0;      // absolute OTSYS_TIME() ms deadline
		bool autoClaim = false;     // #30: written by the passive detector, released by it too
	};
	std::unordered_map<uint32_t, PlayerSpawnClaim> playerClaims_;   // scriptId -> claim
	std::unordered_map<uint32_t, int64_t> lastClaimByGuid_;         // ownerGuid -> last successful claim ms (anti-grief)
	// A real player who has told us they are hunting, whether or not the claim resolved to a known
	// script. The user's rule is deliberately broad: someone who types the claim command has
	// announced intent, and a typo or an unmapped spawn should not cost them the quiet they asked
	// for. Same 1h lifetime as a claim, swept by the same pass.
	std::unordered_map<uint32_t, int64_t> playerHuntEngaged_;       // ownerGuid -> expiry ms
	// Chebyshev distance from a town temple that still counts as "in town", where ambient traffic
	// is wanted even while a hunt is claimed. Only past this does the suppression bite.
	// A TEMPLE PLAZA radius, not a city radius. 60 was wrong by a wide margin: a player hunting in
	// open terrain 46 tiles from the Silvertides temple, with no protection zone and zero NPCs
	// around, was classified as standing in town and never suppressed. Town identity is carried by
	// rules 1 and 3 (protection zone, NPC cluster) — the ones that describe what a town actually
	// IS — and this rule now only covers the square immediately around a temple, where those two
	// can both miss on a bare paved tile.
	static constexpr int32_t ROAM_TOWN_RADIUS = 25;
	// "Shopkeepers are around me." Deliberately tighter than the temple radius: a lone quest NPC
	// parked in a dungeon must not turn that dungeon into a town.
	static constexpr int32_t ROAM_TOWN_NPC_RADIUS = 30;

	// ---- Cast-chat roam digest ----
	// A cast viewer can see bodies arrive and leave but has no idea WHY, so the roam layer is
	// invisible to exactly the audience it exists for. The clutter risk is real, so the emission
	// rule is deliberately conservative: report on CHANGE (a roamer arrived or left, which is the
	// genuinely interesting moment) and otherwise heartbeat once a minute. A static scene therefore
	// costs one line per minute regardless of how many roamers are in it, and nothing at all when
	// there are none.
	//
	// The roster hash covers WHO is nearby, not what each is doing — hashing tasks too would fire a
	// line on every leg change, which at three roamers is a line every few seconds and precisely
	// the clutter this shape avoids. Current tasks still ride the line whenever it is emitted.
	static constexpr int64_t ROAM_CAST_HEARTBEAT_MS = 60000;
	static constexpr int32_t ROAM_CAST_RADIUS = 30;
	static constexpr size_t ROAM_CAST_MAX_LISTED = 4;
	std::unordered_map<uint32_t, std::pair<uint64_t, int64_t>> roamCastLast_;  // watched guid -> {rosterHash, lastEmitMs}
	std::unordered_set<uint32_t> roamCastMuted_;                               // /cavebot <bot> roamcast off
	void tickRoamCastDigest(int64_t nowMs);
	std::string roamTaskBrief(const RoamRun& run) const;
	bool isInTownArea(const Position& p) const;
	bool isPlayerHuntEngaged(uint32_t guid) const;
	// BOT_AMBIENT_ROAM: "is this bot working a monster spawn right now" — the question the roam
	// suppression has always meant to ask. Its own hunt phase answers it for a solo hunter and for
	// a party LEADER; a party MEMBER has no hunt of its own and is answered by its leader.
	// outScript, when given, receives the script actually being worked (the LEADER's for a party
	// member) so the caller can tell a monster spawn from a quest walkthrough without repeating the
	// leader derivation. Left null on a false return.
	bool isBotSpawnEngaged(const BotState& b, const HuntScript** outScript = nullptr) const;
	uint32_t partyLeaderWorkedScriptId(const BotState& b) const;
	void markPlayerHuntEngaged(uint32_t guid);
	static constexpr int64_t PLAYER_CLAIM_DURATION_MS = 3600 * 1000LL; // 1 hour
	static constexpr int64_t PLAYER_CLAIM_COOLDOWN_MS = 30 * 1000LL;   // anti-grief: min gap between a player's claims
	static constexpr int32_t PLAYER_CLAIM_MAX_DIST = 8;               // Chebyshev tiles from a patrol wp to count as "inside" the spawn
	static constexpr int32_t PLAYER_CLAIM_AMBIGUITY_SLACK = 4;        // runner-up within this many tiles of best => ambiguous

	// ---- #30 passive spawn auto-claim (bot_learning.cpp) ----
	// A real player who stays inside a #29 spawn group's area (or fights its monsters there) for
	// botSpawnAutoClaimDwellSec claims that group implicitly, exactly as if they had typed
	// `/cavebot claim`: every pick path already honours playerClaims_ by spawnGroup, live and
	// virtual. The claim is released when the player leaves the area, goes idle, enters a town or
	// logs out. Bots already hunting the group are sent out (LEAVING), not teleported.
	// Default OFF (botSpawnAutoClaimEnable=false), and it never writes playerHuntEngaged_.
	struct AutoClaimTrack {
		std::string group;          // spawn group currently being dwelt in
		uint32_t scriptId = 0;      // nearest script of that group (the claim row's key)
		int64_t enteredAt = 0;      // first sweep seen inside `group`
		int64_t lastInArea = 0;     // last sweep seen inside `group`
		int64_t lastActive = 0;     // last sweep the player moved or attacked
		int64_t fightMs = 0;        // accumulated time spent attacking a monster in the area
		Position lastPos;
		bool claimed = false;
		std::string playerName;     // for the release line: the player may be offline by then
	};
	std::unordered_map<uint32_t, AutoClaimTrack> autoClaimTrack_;   // real player guid -> track
	int64_t autoClaimLastSweep_ = 0;
	static constexpr int64_t AUTOCLAIM_SWEEP_MS = 5000;
	static constexpr int64_t AUTOCLAIM_FIGHT_SHORTCUT_MS = 20000;   // fighting there claims after 20 s
	static constexpr int64_t AUTOCLAIM_ROW_TTL_MS = 5 * 60 * 1000LL; // refreshed every sweep; lapses if the sweep stops
	void tickLearning(int64_t nowMs);   // one call site in tick(): #30 sweep + #96 report
	void tickSpawnAutoClaim(int64_t nowMs);
	int32_t distToSpawnGroup(const Position& pos, const std::string& group) const;
	uint32_t autoClaimEvictGroup(const std::string& group, const std::string& owner);
	void autoClaimRelease(uint32_t guid, AutoClaimTrack& t, const char* reason);

	// ---- #96 learned hunt-danger zones (bot_learning.cpp) ----
	// A bot death (radius 14, +45) or near-death (radius 12, +20) inside a hunt records a zone keyed
	// by script; score caps at 100 and a zone lives 7 days after its last event. Persisted async to
	// `bot_hunt_danger` (database/bots/crystal_bots.sql). Consumers: solo target choice and
	// patrol-waypoint choice skip zones (waypoints live + virtual), and a script with established
	// danger (max score >= 60 or deaths >= 2) becomes party-only: solo picks skip it and party
	// formation tries it first (live + virtual).
	struct DangerZone {
		uint32_t scriptId = 0;
		Position center;
		int32_t radius = 12;
		uint32_t minParty = 2;      // a party at least this big ignores the zone
		int32_t score = 0;
		uint32_t deaths = 0;
		uint32_t nearDeaths = 0;
		int64_t lastSeenS = 0;      // unix seconds
		int64_t expiresAtS = 0;     // unix seconds
	};
	struct DangerSummary {
		int32_t maxScore = 0;
		uint32_t deaths = 0;
		uint32_t nearDeaths = 0;
		uint32_t zones = 0;
	};
	std::vector<DangerZone> dangerZones_;
	std::unordered_map<uint32_t, DangerSummary> dangerSummary_;      // scriptId -> unexpired totals
	std::unordered_set<uint32_t> dangerNearDisarmed_;                // guid: near-death fired, waiting for HP to recover
	mutable uint32_t dangerAvoidTarget_ = 0, dangerAvoidWp_ = 0, dangerAvoidPick_ = 0, dangerConvert_ = 0;
	int64_t dangerLastReport_ = 0;
	static constexpr int32_t DANGER_DEATH_RADIUS = 14;
	static constexpr int32_t DANGER_NEAR_RADIUS = 12;
	static constexpr int32_t DANGER_DEATH_SCORE = 45;
	static constexpr int32_t DANGER_NEAR_SCORE = 20;
	static constexpr int32_t DANGER_SCORE_CAP = 100;
	static constexpr int64_t DANGER_TTL_S = 7LL * 24 * 3600;
	static constexpr int32_t DANGER_PARTY_SCORE = 60;
	static constexpr uint32_t DANGER_PARTY_DEATHS = 2;
	static constexpr int32_t DANGER_NEAR_REARM_PCT = 50;
	void loadDangerZones();
	void rebuildDangerSummary();
	void recordDanger(const BotState& bot, uint32_t scriptId, const Position& pos, bool death, const char* why);
	uint32_t dangerPartySize(const BotState& bot) const;
	bool dangerAvoids(const BotState& bot, uint32_t scriptId, const Position& pos) const;
	bool dangerWantsParty(uint32_t scriptId) const;
	void dangerNoteHealth(BotState& bot, const std::shared_ptr<Player>& player);
	void dangerNoteDeath(BotState& bot, const std::shared_ptr<Player>& player);
	size_t dangerSkipPatrolIdx(const BotState& bot, const HuntScript& s, size_t idx, bool isVirtual);
	void dangerPreferForParty(std::vector<const HuntScript*>& eligible, const char* path);
	void dangerReport(int64_t nowMs);
	std::string dangerCommand(const std::string& args);
	void clearPvpMarks(const std::shared_ptr<Player>& player);
	std::string pvpGlobalCommand(const std::string& command);
	std::string pvpTestCommand(BotState& bot, const std::shared_ptr<Player>& player, const std::string& command);
	std::string learningBotCommand(BotState& bot, const std::shared_ptr<Player>& player, const std::string& botName, const std::string& command);

	// Area matrix table (parsed from data/scripts/lib/register_spells.lua at engine init).
	// Used by isInAreaMatrix for exact-source-of-truth AOE hit prediction.
	std::unordered_map<std::string, AreaMatrix> areaMatrices_;

	// City POIs (loaded from MySQL at startup)
	std::unordered_map<uint32_t, std::vector<BotPOI>> cityPOIs_; // townId -> POIs
	std::unordered_map<uint32_t, int64_t> advStoneTripDeadline_; // guid -> whole-trip deadline (ms)

	// City route graphs (loaded from MySQL at startup)
	std::unordered_map<uint32_t, CityRouteGraph> cityRouteGraphs_; // townId -> graph

	// BOT_NAV_REALISM Phase 8 increment 1: NPC approach anchors, built at runtime from live NPCs.
	// Solves "the shopkeeper stands behind a counter you cannot walk onto": for each NPC we
	// precompute the tiles a bot may legally stand on to talk to it (walkable, within talk range,
	// clear line of sight). Keyed by NPC name -> instances, so same-named NPCs in different towns
	// coexist and callers pick the nearest. Rebuilt on every /cavebot reload via loadHuntData().
	struct NpcAnchor {
		Position npcPos;
		uint32_t townId = 0;
		std::vector<Position> approachTiles; // ranked nearest-first, K <= 6
	};
	std::unordered_map<std::string, std::vector<NpcAnchor>> npcAnchors_;
		// townId -> anchored NPC names in that town. Lets the POI picker offer "visit a random NPC"
	// as ONE candidate slot without creating bot_city_pois rows: the anchors are already
	// rebuilt every reload, so this index is free and can never drift from them.
	std::unordered_map<uint32_t, std::vector<std::string>> npcNamesByTown_;
	// Debug-pinned bots: never self-assign work (doActivityReroll returns early) and never
	// hibernate (hibernateBot refuses them on every path except a `/cavebot <bot> hibernate` that
	// names the bot, #276; a party leader's cascade follows the leader). Set by
	// `/cavebot <name> pin on`, which `reload debug,<names>` issues for each debug bot.
	// A member rather than a BotState field: BotState is the ABI boundary.
	std::unordered_set<uint32_t> s_debugPinned;
	// PERF STRESS HARNESS: probe bots. A probe is an ordinary bot flagged as if a human were
	// cast-watching it (Player::setSyntheticCastViewers), which makes every observer gate in the
	// engine AND in bot_hibernation.lua treat it as a camera -- so it wakes neighbours, exempts
	// them from the AI budget and arms the observed-tier behaviours, exactly as a real player
	// walking around would. Probes are also pinned, so they never wander off their itinerary.
	// A member for the same reason s_debugPinned is one: BotState is the ABI boundary.
	std::unordered_set<uint32_t> s_probeBots;
	// guid -> NPC name this bot is walking to for a social visit, so the arrival handler knows
	// who to greet. A member (not a BotState field) because BotState is the ABI boundary; the
	// POI picker and the IDLE arrival handler live in different TUs but share this one instance.
	std::unordered_map<uint32_t, std::string> s_pendingNpcVisit;
	void buildNpcApproachAnchors();

	// Phase 8 increment 2: pick a legal tile to stand on to talk to `npcName`, claiming it so no
	// other bot walks to the same spot. Returns false only when the NPC has no anchors at all.
	// `outIsFallback` reports that every proper approach tile was taken and we settled for a
	// nearby tile without line of sight (walk-up-and-wait) — never a teleport.
	bool resolveNpcApproach(const BotState& bot, const std::string& npcName,
	                        Position& outTile, bool& outIsFallback);
	// Drop every approach-tile claim held by this bot (arrival, abort, hibernate, death).
	void releaseNpcApproach(uint32_t guid);

	// BOT_LIVENESS_PACK Phase C.3: safe-fidget item allowlist, loaded once at engine
	// init from bot_market_item_prices WHERE marketable=1 AND market_max > 0 AND
	// market_max < botFidgetMaxItemValueGp. Quest / soulbound / untradeable items
	// have marketable=0 in the catalog so they're auto-excluded.
	std::vector<uint16_t> safeFidgetItemIds_;

	// BOT_LIVENESS_PACK perf hotfix: g_configManager().getNumber() takes a mutex
	// per call, which at 500 bots × 5Hz × ~8 reads per tickLivenessBehaviors
	// produced ~22% CPU just in config plumbing (gdb caught the dispatcher in
	// ConfigManager::getInstance at saturation). Cache all liveness-pack config
	// values in a struct, refresh every 5s. All hot-path reads now consult the
	// cache, not g_configManager.
	struct LivenessCfg {
		int32_t poiWeightDepot = 40, poiWeightDepotOutside = 20, poiWeightTemple = 10;
		int32_t poiWeightBoat = 20, poiWeightShop = 10, poiWeightNpc = 8, poiWeightAdvStone = 10;
		// Master switch for the scoped route planner (see BOT_NPC_VISIT_PCT). 0 = the NPC
		// candidate is never even sampled, so the feature costs nothing while disabled.
		int32_t npcVisitPct = 0;
		// BOT_SUPPLY_REALISM. Same "0 = never sampled" contract as npcVisitPct for fishPct.
		int32_t poiWeightWater = 15;
		// BOT_HOUSE_VISIT. Same contract again for houseVisitPct.
		int32_t poiWeightHouse = 0;
		int32_t houseVisitPct = 0;
		int32_t houseIdleMinSec = 120, houseIdleMaxSec = 600;
		int32_t houseMaxDist = 150, houseMaxOccupants = 2;
		int32_t houseSettleSec = 45;
		// BOT_SHRINE_IDLE. Same "0 = never sampled" contract again for shrineVisitPct. The two
		// weights are TABLE B rows and are included in validatePoiTable's sum-to-100.
		int32_t poiWeightRewardShrine = 0, poiWeightImbuingShrine = 0;
		int32_t shrineVisitPct = 0;
		int32_t shrineMaxOccupants = 2;
		int32_t shrineIdleMinSec = 60, shrineIdleMaxSec = 240;
		int32_t shrineSettleSec = 45;
		// BOT_ACTIVITY_PCT TABLE C. Replaced the single houseSubActivityPct dial.
		int32_t houseIdlePct = 26, houseHirelingPct = 20, houseDummyPct = 20, houseLockerPct = 19;
		int32_t houseShrinePct = 15;
		// #102 realism (batch 7): bed sleep (#27) and disguised rescues (#104).
		int32_t bedSleepPct = 10, bedSleepMinSec = 900, bedSleepMaxSec = 3600;
		bool rescueDisguise = true;
		int32_t rescueMaxDeferSec = 90;
		int32_t fishPct = 0;
		int32_t fishMaxDist = 150, fishMaxDz = 7;
		int32_t fishCastIntervalMinMs = 1000, fishCastIntervalMaxMs = 2000;
		int32_t fishDurationMinSec = 120, fishDurationMaxSec = 420;
		int32_t fishMaxSpotsPerTown = 64, fishZBand = 1;
		int32_t potionChancePct = 8, potionMinIntervalMs = 20000;
		// #187: mana comes from potions, not instant refills (bot_supply.cpp maybeCombatPotion).
		bool manaPotionEnable = true, potionLogAll = false;
		int32_t manaPotionPct = 70, knightManaPotionPct = 60, knightHealthPotionPct = 60;
		// knight mana (#187 follow-up): spell heals from 88 % HP, attacks keep no mana reserve, a
		// health potion between knightHealthPotionPct and 85 % only when the heal is unaffordable.
		int32_t knightHealSpellPct = 88, knightAttackManaReservePct = 0, knightHealthPotionNoSpellPct = 85;
		int32_t knightManaFloorPct = 30, knightManaFloorMinHpPct = 35; // #515 r3
		int32_t spiritPotionHpPct = 70, potionJitterMs = 400;
		int32_t flaskDropIntervalSec = 60, flaskDropMinCount = 3, wakeManaFullSec = 180;
		int32_t attackManaReservePct = 0;
		int32_t ultAoeMinMonsters = 3; // PvE gate for ultimate AoE (ResolvedSpell::isUltimateAoe)
		bool partyMonkEnable = true;   // #197: botPartyMonkEnable (5th party slot)
		bool monkLogAll = false;       // #197: botMonkLogAll ([MONK] lines for every monk)
		// #508: botPartyTeamMinLevelPct / botPartyTeamMinMembers (party team gate, partyTeamGateAllows)
		int32_t partyTeamMinLevelPct = 48, partyTeamMinMembers = 4;
		int32_t foodChancePct = 6, foodMinIntervalMs = 60000;
		int32_t runeCraftChancePct = 10;
		int32_t runeCraftIntervalMinMs = 8000, runeCraftIntervalMaxMs = 25000;
		bool runeCraftRefillMana = true;
		int32_t supportSpellChancePct = 35;
		int32_t supportSpellIntervalMinMs = 15000, supportSpellIntervalMaxMs = 45000;
		int32_t dwellRerollMinSec = 60, dwellRerollMaxSec = 300;
		int32_t dwellPoiMinSec = 180, dwellPoiMaxSec = 900;
		int32_t dwellNpcMinSec = 15, dwellNpcMaxSec = 60;
		int32_t dwellPostTravelSec = 60;
		int32_t advStoneDwellIdleMinSec = 60, advStoneDwellIdleMaxSec = 300;
		int32_t advStoneDwellChestMinSec = 300, advStoneDwellChestMaxSec = 1200;
		int32_t advStoneDwellDummyMinSec = 180, advStoneDwellDummyMaxSec = 1800;
		int32_t mountChancePct = 60;
		int32_t poiCrowdCapCount = 3, poiCrowdCapRadius = 2;
		// Player-proximity weighting (2026-06-15) — bias hibernated bots' next task/location
		// toward routes/towns near real-player / cast-watched-bot anchors. See §BOT_PLAYER_PROXIMITY_WEIGHTING.
		bool proxEnabled = true, proxAwake = false;
		int32_t proxBaselineWeight = 1, proxNearTiles = 100, proxMidTiles = 350;
		int32_t proxBonusNear = 18, proxBonusMid = 6, proxSampleCap = 8, proxTravelCatBonus = 25;
		int32_t turnInPlaceChancePct = 20, turnInPlaceIntervalTicks = 25;
		int32_t walkPauseChancePct = 2, walkPauseMinMs = 400, walkPauseMaxMs = 5000, walkPauseMaxPerRoute = 3;
		int32_t walkPauseObservedChancePct = 12, walkPauseObservedMinMs = 500, walkPauseObservedMaxMs = 20000, walkPauseObservedMaxPerRoute = 8;
		int32_t fidgetChancePct = 25, fidgetIntervalMinSec = 60, fidgetIntervalMaxSec = 300;
		int32_t fidgetMaxItemValueGp = 500;
		int32_t chatCooldownMinMs = 30000, chatCooldownMaxMs = 300000;
		int32_t worldChatIntervalMinMs = 1200000, worldChatIntervalMaxMs = 2400000;
		int32_t advertisingIntervalMinMs = 300000, advertisingIntervalMaxMs = 600000;
		int32_t chatAntiRepeatRingSize = 8;
		int32_t chatMasterChancePct = 100;  // Fix #10: master "try to talk" gate
		bool chatVerboseLog = false;
		bool telemetryEnabled = false;  // gate best-effort bot_chat_emissions writes
		bool personalityRerollOnRestart = true;
		bool hibernatedChatEnabled = true;  // Fix #11: hibernated bots emit channels
		// Count of non-bot, non-removed Players (i.e. real human players online).
		// Refreshed alongside config every 5s. Used to gate channel chat: when 0
		// real players are online, channel posts have no human reader, so we
		// silence them entirely to save dispatcher cycles. Cast viewers watching
		// a bot still see local-say chat from awake bots they're watching.
		int32_t realPlayerCount = 0;
		int64_t lastRefreshMs = 0;
	};
	mutable LivenessCfg livenessCfg_;
	// Non-const: also re-staggers bot chat timers on realPlayerCount 0->N
	// transition (legacy login-flood fix, 2026-06-04). The cached LivenessCfg
	// mutation alone would still fit a const + mutable cache pattern, but
	// re-jittering bots_ doesn't.
	void refreshLivenessCfgIfStale(int64_t maxAgeMs = 5000);

	// ---- BOT_CORPSE_LOOT (see the block above LootRun in this header) ----
	// Shared gate preamble for all three passes, so the "never while a real player is
	// in the party" belt provably covers every one of them.
	bool lootGatePasses(BotState& bot, const std::shared_ptr<Player>& player);
	bool lootOwnerIsOurs(const std::shared_ptr<Player>& player, uint32_t ownerId);
	bool lootRealPlayerOnScreen(BotState& bot, const std::shared_ptr<Player>& player);
	bool botMayOpenCorpse(BotState& bot, const std::shared_ptr<Player>& player,
		const std::shared_ptr<Container>& corpse);
	void openCorpse(BotState& bot, const std::shared_ptr<Container>& corpse,
		const Position& at, const char* mode);
	void tickCorpseCensus(BotState& bot);
	bool tickCorpseOpenAdjacent(BotState& bot);
	void openNearbyCorpses(BotState& bot, const std::shared_ptr<Player>& player,
		const std::shared_ptr<Container>& first, const Position& firstPos, const Position& me);
	bool tickCorpseWalk(BotState& bot);
	std::shared_ptr<Container> pickCorpseToWalk(BotState& bot, const std::shared_ptr<Player>& player,
		const LootRun& run, Position& outPos);
	bool corpseWalkPending(BotState& bot, const std::shared_ptr<Player>& player);
	bool lootStepTo(BotState& bot, const std::shared_ptr<Player>& player, const Position& target);
	// cancelWalk stops the queued route too. Ending the RUN is not enough: the bot keeps
	// walking to a corpse we already gave up on, and while that route drains it also
	// blocks combat's own retreat (chaseTarget yields to a non-empty listWalkDir exactly
	// like we do). Arrival is the one ending that must NOT cancel.
	void endLootRun(BotState& bot, bool blacklist, bool cancelWalk = true);
	void clearLootState(uint32_t guid);

	// In a team hunt of bots only, everybody opens the bodies (bot_partyloot.cpp).
	struct TeamLootPass;
	void tickTeamLoot(int64_t now);
	void tickTeamLootOf(uint32_t partyHuntId, uint32_t leaderGuid, int64_t now);
	void teamLootCensus(TeamLootPass& pass);
	void teamLootPassing(TeamLootPass& pass);
	void teamLootLookRound(TeamLootPass& pass);
	void teamLootWalks(TeamLootPass& pass);
	void teamLootShare(TeamLootPass& pass);
	void endTeamLootWalk(BotState& bot, uint8_t why);
	bool teamLootActive(const BotState& leader) const; // the team opens bodies, not the leader's own passes
	bool teamLootHolds(const BotState& leader) const;  // the leader stands still for it
	bool teamLootWalking(uint32_t guid) const;         // the bot goes to a body, or waits beside it
	bool teamLootClaimed(const BotState& bot, const std::shared_ptr<Container>& corpse) const;
	static bool realPlayerInParty(const std::shared_ptr<Player>& player); // as leader, member or invited
	bool raidLootClaimed(uint32_t guid, const std::shared_ptr<Container>& corpse) const; // bot_boss.cpp
	void teamLootOpened(const BotState& bot, const std::shared_ptr<Container>& corpse);
	void dropTeamLootWalk(uint32_t guid);
	void dropTeamLoot(uint32_t partyHuntId);
	std::string teamLootReport(bool on) const;
	void logTeamLoot() const;
	std::string teamLootCommand(const std::string& arg);
	static bool partyRetreating(uint32_t leaderGuid); // The team falls back (bot_party.cpp)

	// BOT_CHAT_LIVENESS_V2: chat template corpus, loaded from
	// data/bot_chat/phrases.json at engine init / reload. Categories: idle,
	// banter (ex-world_chat), combat, flee, depot, npc_greet, travel,
	// advertising. Each bucket: per-category emission chance + template list.
	// Templates support %placeholder substitution (%city, %town, %vocation,
	// %item, %price, %stack, %creature, %spawn, %level). Advertising templates
	// carry a parallel intent tag so a bot stays in its buy/sell lane
	// (personalitySeed parity) instead of selling X then buying X back.
	struct ChatBucket {
		uint8_t chance = 0;
		std::vector<std::string> templates;
		// Parallel to templates; only populated for advertising.
		// 0 = neutral, 1 = sell, 2 = buy. Empty vector = all neutral.
		std::vector<uint8_t> intents;
	};
	std::unordered_map<std::string, ChatBucket> chatCatalog_;

	// Curated trade item list for Advertising %item/%price substitution.
	// v2: loaded from phrases.json "trade_items" (103 curated entries with
	// community aliases + live-market price ranges); the old 30-item hardcoded
	// table remains as fallback when the JSON lacks the section.
	struct TradeEntry {
		std::string name;
		int32_t priceMinGp;
		int32_t priceMaxGp;
		uint8_t intent = 0;  // 0=both, 1=sell-only, 2=buy-only
		std::vector<std::string> aliases;  // "ssa", "mpa", ... used ~40% of rolls
	};
	std::vector<TradeEntry> tradeCatalog_;

	// BOT_CHAT_LIVENESS_V2: chat tunables from phrases.json _meta.config.
	// Deliberately NOT in config.lua / LivenessCfg: new ConfigManager keys live
	// in the main binary and would force a full rebuild; this struct reloads
	// with the corpus on /cavebot reload.
	struct ChatCfg {
		uint8_t worldChatMode = 1;       // 0=off, 1=local (default), 2=channel (legacy)
		int32_t banterSharePct = 60;     // local slot: % of attempts using banter vs idle
		int32_t dedupWindowAdvertisingMs = 300000;
		int32_t dedupWindowBanterMs = 600000;
		int32_t playerThrottleMinMs = 20000, playerThrottleMaxMs = 45000;
		int32_t replyChancePct = 60;     // local-say keyword reply chance
		int32_t pmReplyChancePct = 90;   // PM reply chance
		int32_t replyDelayMinMs = 1500, replyDelayMaxMs = 5000;  // human typing delay
		int32_t replyCooldownPerBotMs = 60000;
		// #105 conversation ownership. One bot owns a player's conversation from its first answer
		// until the player has been silent for convoOwnerWindowMs; within that window no other bot
		// answers him (unless he addresses another bot by name, which hands the thread over). The
		// owner answers follow-ups at convoReplyChancePct after a convoReplyCooldownMs floor instead
		// of the 60 s per-bot reply cooldown, and falls silent after convoExchangeCap answers. A
		// line is answered only when its intent score reaches replyIntentGate (keyword 2-3,
		// addressed by name +3, inside an owned thread +1). convoAntiRepeat = how many of the
		// owner's last lines it will not say again in the same thread.
		int32_t convoOwnerWindowMs = 30000;
		int32_t convoExchangeCap = 10;
		int32_t convoReplyChancePct = 90;
		int32_t convoReplyCooldownMs = 4000;
		int32_t replyIntentGate = 3;
		int32_t convoAntiRepeat = 5;
		// #23 ASCII art (the "art" class of the human chat corpus, data/bot/authored/chat_lines.csv).
		// asciiMaxPx: widest art line kept, in pixels of the client's speech-bubble font
		// (verdana-11px-rounded); OTClient wraps a bubble line at 275 px and a wrapped figure is a
		// broken figure. One figure per real observer per asciiObserverCooldown{Min,Max}Ms (rolled
		// per observer when stamped); the same figure is never said again by ANY bot within
		// asciiDedupWindowMs. Reactive figures: a bot that answered a player's greeting / thanks
		// follows up with a friendly figure at asciiGreetPct / asciiThanksPct; an insult said near
		// bots draws a rude figure from the nearest eligible bot at asciiInsultPct.
		bool asciiEnabled = true;
		int32_t asciiMaxPx = 275;
		int32_t asciiObserverCooldownMinMs = 900000, asciiObserverCooldownMaxMs = 1800000;
		int32_t asciiDedupWindowMs = 1800000;
		int32_t asciiGreetPct = 8, asciiThanksPct = 12, asciiInsultPct = 25;
		int32_t asciiDelayMinMs = 1200, asciiDelayMaxMs = 3500;
	};
	ChatCfg chatCfg_;

	// #23: ASCII-art figure state. asciiObserverNext_: real player creature id -> earliest time any
	// bot may show him another figure. asciiRecent_: corpusLines_ index -> last time any bot said it.
	// pendingAscii_: reactive figures waiting out their typing delay (processPendingReplies).
	std::unordered_map<uint32_t, int64_t> asciiObserverNext_;
	std::unordered_map<uint32_t, int64_t> asciiRecent_;
	struct PendingAscii {
		int64_t fireAtMs = 0;
		uint32_t botGuid = 0;
		uint32_t playerId = 0;
		uint8_t mood = 0;        // CorpusLine::artMood wanted
		const char* why = "";    // greet | thanks | insult
	};
	std::vector<PendingAscii> pendingAscii_;
	// Observer gate + per-observer cooldown + cross-bot dedup for art line idx said by `player`.
	// Fills `to` (first real observer's name) and `refuse` (reason) for the journal.
	bool asciiGate(const std::shared_ptr<Player>& player, int32_t idx, int64_t now, std::string& to, std::string& refuse);
	void asciiStamp(const std::shared_ptr<Player>& player, int32_t idx, int64_t now);
	int32_t asciiPickByMood(uint8_t mood) const;
	void asciiQueue(BotState& bot, uint32_t playerId, uint8_t mood, const char* why, int64_t now);
	void processPendingAscii(int64_t now);

	// #105: one record per real player (creature id) who has spoken near bots recently.
	struct Conversation {
		uint32_t ownerGuid = 0;     // the bot that owns the thread (0 = none yet)
		int64_t lastSayMs = 0;      // the player's last line near bots (window anchor)
		int32_t exchanges = 0;      // answers the owner has given in this thread
		bool ended = false;         // cap reached or the player said bye: owner stays silent
		std::vector<size_t> recentLines; // hashes of the owner's last lines (anti-repeat)
	};
	std::unordered_map<uint32_t, Conversation> conversations_;


	// BOT_PVP_REALISM: tunables for realistic PvP movement + field-rune play.
	// Hot-reloadable from phrases.json _meta.config (same mechanism as ChatCfg —
	// no config.lua key / full rebuild needed). Each enable* flag independently
	// disables a behavior at runtime via /cavebot reload so PvP regressions can be
	// bisected without a server restart. All defaults ON.
	struct PvpCfg {
		bool enableReposition = true;  // distance-voc kite away from the human attacker
		bool enableDance = true;       // knight melee dance + mage lateral strafe
		bool enableHaste = true;       // cast best-available haste on flee / low-HP
		bool enableMagicWall = true;   // place magic wall runes (block escape / pursuit)
		bool enablePzAwareFlee = true; // don't route to an unreachable PZ while pz-locked
		bool enableAoeBias = true;     // bias scoring toward AoE/wave vs a lone player
		int32_t mageKeepDist = 3;      // sorcerer/druid desired PvP distance
		int32_t paladinKeepDist = 4;   // paladin desired PvP distance
		int32_t danceChancePct = 18;   // per-eligible-tick chance to dance/strafe
		int32_t danceCooldownMs = 900; // min interval between dance steps
		int32_t hasteHpPct = 50;       // cast haste in combat below this HP%
		int32_t hasteCooldownMs = 4000;// min interval between haste attempts
		int32_t fleeHpPct = 30;        // COMBAT->FLEEING when HP drops below this %
		int32_t wallChancePct = 70;    // chance to place a wall when the trigger fires
		int32_t wallCooldownMs = 5000; // min interval between wall placements per bot
		int32_t aoeBiasPct = 35;       // % score bonus applied to AoE/wave vs a player
	};
	PvpCfg pvpCfg_;

	// BOT_PVP_REALISM: per-baseVoc haste spell words, strongest-castable first.
	// Resolved at init from the server spell registry (vocation gating). Index by
	// baseVoc (kBotBaseVocs); unused entries stay empty.
	std::vector<std::string> resolvedHaste_[BOT_VOC_SLOTS];

	// Lexicon for %creature/%spawn level-gated substitution (fallback when the
	// bot has no active hunt). level_min/max of 0 = unknown bracket.
	struct LexCreature { std::string name; int32_t levelMin = 0, levelMax = 0; };
	struct LexSpawn { std::string name; std::string town; int32_t levelMin = 0, levelMax = 0; };
	std::vector<LexCreature> lexCreatures_;
	std::vector<LexSpawn> lexSpawns_;

	// Phase F keyword replies: trigger group -> reply lines.
	std::unordered_map<std::string, std::vector<std::string>> replyCatalog_;

	// Phase C global anti-repeat: hash of final RENDERED lowercased text ->
	// last emit OTSYS_TIME. Scoped to advertising + banter only (short social
	// tokens like "gg" must stay repeatable across bots). Pruned on insert;
	// resets on /cavebot reload (fresh engine instance) by design.
	std::unordered_map<uint32_t, int64_t> recentGlobalChat_;

	// Phase D per-player flood throttle: real player creature ID -> last time
	// ANY bot emitted ambient local chat near them. Pruned on access.
	std::unordered_map<uint32_t, int64_t> playerChatThrottle_;

	// Phase F pending replies (delayed so replies feel typed, not instant).
	struct PendingReply {
		int64_t fireAtMs = 0;
		uint32_t botGuid = 0;
		uint32_t playerId = 0;   // creature id of the player being answered
		bool isPm = false;
		std::string group;       // replyCatalog_ key
	};
	std::vector<PendingReply> pendingReplies_;
	void processPendingReplies(int64_t now);
	static std::string classifyReplyTrigger(const std::string& text, bool isPm);

	// ---- #416 human chat corpus (bot_chat.cpp), ported from the behaviour-model round 2 ----
	// data/bot/authored/chat_lines.csv (lines real players said, by class / language / situation),
	// chat_pairs.csv (which line answered which), chat_langs.csv (speaker shares). With
	// botChatCorpus on, the ambient local-chat slot says corpus lines (corpusAmbientSay); bursts and
	// bot/player conversations ride pendingCorpusReplies_. Local say only, never a channel.
public:
	static constexpr size_t kCorpusClsCount = 8; // other laugh question greet bye trade art spam
	// The situations a chat line fits (chat_lines.csv `situation`), one bit each. `*` = the five
	// non-war places. npc = NPC talk, never said in public.
	enum ChatSit : uint16_t {
		CSIT_IDLE_TOWN = 1, CSIT_DEPOT = 2, CSIT_TEMPLE = 4, CSIT_HUNT = 8, CSIT_PARTY = 16, CSIT_PVP = 32,
		CSIT_TRADE = 64, CSIT_GREET = 128, CSIT_NPC = 256, CSIT_REACT = 512, CSIT_REPLY = 1024
	};
	static constexpr size_t kChatSitCount = 11;
	static constexpr uint16_t kChatSitStar = CSIT_IDLE_TOWN | CSIT_DEPOT | CSIT_TEMPLE | CSIT_HUNT | CSIT_PARTY;
	static constexpr uint16_t kChatSitAny = 0xFFFF; // no filter
	struct CorpusLine {
		std::string text;     // the original, when it may be said (empty = say english)
		std::string english;
		uint32_t weight = 0;
		uint8_t cls = 0, lang = 0;
		bool hasName = false; // holds %name: needs someone nearby to address
		uint16_t sit = kChatSitStar; // the situations it fits (ChatSit bits)
		uint32_t id = 0;      // chat_lines.csv id (journal: [CHAT_ASCII] fig=)
		uint8_t artMood = 0;  // #23, art lines only: 0 other, 1 face, 2 friendly, 3 rude
	};
	struct CorpusPool {
		std::vector<uint32_t> idx;  // corpusLines_ indices
		std::vector<uint64_t> cum;  // cumulative weights
	};
	struct HumanCfg {
		uint32_t allowedLangMask = 0; // bit per corpusLangCodes_ index; bit 0 (xx) and en always
		std::string languagesRaw = "en";
		bool corpus = true, logAll = false;
		int32_t burstPct = 50, burstP50 = 3500, burstP90 = 14000;
		int32_t replyPct = 45, replyDecayPct = 65, replyMaxDepth = 4, replyP50 = 1800, replyP90 = 5000, replyPlayerPct = 10;
		int64_t loadedAt = 0;
	};
	struct PendingCorpusReply {
		int64_t fireAt = 0;
		uint32_t botGuid = 0;
		uint32_t speakerId = 0;   // creature id of whoever said the prompt
		int32_t prompt = -1;      // corpusLines_ index of the prompt, -1 = a player's free text
		uint8_t promptCls = 0;
		uint8_t depth = 1;        // 0 = a burst: the speaker's own follow-up line
		Position speakerPos;
	};
	// Per-bot corpus state (the behaviour branch keeps it in BehavBot).
	struct CorpusBot {
		uint8_t lang = 0;         // corpus language index (corpusLangCodes_), drawn once per guid
		bool langDrawn = false;
		std::array<int32_t, 6> recentLines { -1, -1, -1, -1, -1, -1 }; // anti-repeat ring
		uint8_t recentNext = 0;
	};
	const HumanCfg& humanCfg();
private:
	static uint16_t chatSitParse(const std::string& s);
	static const char* chatSitName(size_t bit);
	// Where the bot stands, as ChatSit bits (depot / temple / town / hunt, + party, + pvp) | extra.
	uint16_t chatSituationOf(const BotState& bot, const std::shared_ptr<Player>& player, uint16_t extra = 0) const;
	void loadChatCorpus();
	CorpusBot& corpusBotFor(uint32_t guid);
	uint8_t corpusLangOf(CorpusBot& cb, uint32_t guid);
	bool corpusLangAllowed(uint8_t lang) const;
	// A line that does not fit sit is not picked; a class with nothing that fits falls back to
	// class other (so the volume stays the same).
	int32_t corpusPick(uint8_t cls, uint8_t lang, const CorpusBot& cb, uint16_t sit = kChatSitAny);
	int32_t corpusPickReply(int32_t prompt, uint8_t promptCls, uint8_t lang, const CorpusBot& cb, uint16_t sit = kChatSitAny);
	// Says corpus line `idx` (local say). Fills why on refusal. replyTo: the creature a %name
	// addresses first (a reply's speaker). reply = reactive: passes the per-player throttle.
	bool corpusSayLine(BotState& bot, const std::shared_ptr<Player>& player, CorpusBot& cb, int32_t idx,
	                   bool reply, uint32_t replyTo, std::string& why);
	// The ambient local-chat slot with botChatCorpus on (bot_liveness.cpp): tryEmitChat's chance
	// and cooldown gates, a class drawn by corpus weight, then corpusSayLine. True = said.
	bool corpusAmbientSay(BotState& bot, const std::shared_ptr<Player>& player);
	bool corpusActive();
	void corpusOfferReply(BotState* speakerBot, uint32_t speakerId, const Position& at, int32_t prompt, uint8_t promptCls, uint8_t depth);
	void processCorpusReplies(int64_t now);
	std::string corpusStatusText() const;

	std::vector<CorpusLine> corpusLines_;
	std::vector<std::string> corpusLangCodes_;   // index -> ISO code; 0 = "xx" (universal), 1 = "en"
	std::vector<double> corpusLangCum_;          // speaker-share cumulative, parallel to corpusLangCodes_
	std::array<std::vector<CorpusPool>, kCorpusClsCount> corpusPools_;   // [class][lang]
	std::array<uint64_t, kCorpusClsCount> corpusClsWeight_ {};          // ambient class draw
	std::unordered_map<uint32_t, CorpusPool> corpusPairs_;               // prompt idx -> replies
	std::array<std::array<uint64_t, kCorpusClsCount>, kCorpusClsCount> corpusClsTrans_ {};
	std::vector<PendingCorpusReply> pendingCorpusReplies_;
	std::unordered_map<uint32_t, CorpusBot> corpusBots_;
	HumanCfg humanCfg_;
	// [CHAT_CORPUS] 10-min counters: said by class, replies queued/said/dropped, refusals by reason.
	struct CorpusCounters {
		std::array<uint32_t, kCorpusClsCount> said {};
		uint32_t bursts = 0, replyQueued = 0, replySaid = 0, replyDropped = 0;
		uint32_t translated = 0, original = 0, nameFilled = 0;
		uint32_t refusedUnobserved = 0, refusedThrottle = 0, refusedName = 0, refusedOther = 0;
		uint32_t offsitRejected = 0, sitFellBack = 0, sitNoFit = 0;
	};
	CorpusCounters corpusWin_;
	uint64_t corpusSaidTotal_ = 0;
	int64_t corpusLastReportAt_ = 0;

	// Adventurer's Stone shared route (single global route, town_id=0 in DB)
	std::vector<Waypoint> adventurerStoneRoute_;

	// Travel positions (loaded from data/bot/authored/travel_positions.csv at startup,
	// joined against town_mapping.csv)
	// Multiple positions per town supported (e.g. Farmine boat + carpet, Kazordoon boat + carpet)
	// Each entry is {position, routePOI} where routePOI is "boat" or "carpet"
	std::unordered_map<uint32_t, std::vector<std::pair<Position, std::string>>> travelPositions_;
	std::unordered_map<uint32_t, std::string> travelTownNames_; // townId -> source_name (e.g. "Edron")
	// #420: the travel keywords each NPC serves (data/bot/authored/npc_travel_keywords.csv, generated from
	// the NPC scripts by tools/travel_keywords/extract_npc_travel.py): lowercase NPC name -> (keyword, where
	// the NPC sends the passenger). Town travel says the keyword the dock's captain serves for the
	// destination (Rathleton is `oramond` to the captains) and prefers a dock whose captain serves it.
	std::unordered_map<std::string, std::vector<std::pair<std::string, Position>>> npcTravelKeywords_;

	// All-to-all travel destination map. Built once at end of loadTravelPositions() from
	// (travelPositions_ ∩ cityRouteGraphs_ with boat→depot or carpet→depot).
	// Replaces the legacy hardcoded neighbor allowlist. Bots virtualize transit, so any
	// (src, dest) pair works as long as src has travel_positions and dest has both
	// travel_positions AND a boat→depot/carpet→depot city route for walk_from_boat.
	std::unordered_map<uint32_t, std::vector<uint32_t>> travelDestinationsCache_;

	// VT_LAG false-positive fix (2026-06-08): per-bot last virtualTick advance timestamp.
	// Was a static local inside virtualTick(); moved to instance member so hibernateBot
	// can reset it on awake→hibernated transition. Without the reset, a bot that woke
	// (player nearby) for N minutes then re-hibernated would trigger a spurious N-minute
	// VT_LAG on its next virtualTick visit, because virtualTick skips non-hibernated
	// bots and so the stored timestamp froze at the last hibernated-visit time.
	std::unordered_map<uint32_t, int64_t> lastVirtualAdvanceMs_;

	// Liveness diagnostics (2026-06-09): wake-outcome counters over a sliding 60s window.
	// Reset by [PROXIMITY] periodic log every 60s. Tells us, when the user observes few
	// awake bots at a depot/temple, whether wakes are being TRIED at all (population
	// issue), GATED by density cap (cap saturated), or silently failing in placement
	// (chooseWakePosition/walkBack returned a bad position).
	uint32_t wakeTried60s_ = 0;
	uint32_t wakeGated60s_ = 0;
	uint32_t wakeGranted60s_ = 0;
	// #115: proximity wakes NOT tried because the same bot was density-gated < 5 s ago (see
	// wakeBot). Not part of tried/gated/granted.
	uint32_t wakeDeferred60s_ = 0;
	int64_t wakeStatsWindowStartMs_ = 0;

	// HUNT phase-transition diagnostics (2026-06-10). Triangulates why hibernated bots
	// appear to freeze in HUNT state overnight despite virtualAdvanceHunting being called
	// every virtualTick visit. huntPhaseEnteredMs_ tracks when each bot last changed
	// huntPhase; lastHuntStuckWarnMs_ rate-limits per-bot stuck warnings so a chronic
	// stuck bot doesn't spam. Captures (a) when transitions actually fire (info line)
	// and (b) which bots have been frozen in a phase > 30 min (warn).
	// #231: keyed by the (phase, script) it was stamped for. Only the virtual sim's own transitions
	// used to refresh it, so a bot that changed phase LIVE (or got a new hunt, a recovery route, a
	// party) kept an hours-old stamp and read "stuck" on its next virtual tick: 542 false
	// [HUNT:STUCK] in the 2026-11-24 soak. A stamp for another phase or script is restarted.
	struct HuntPhaseStamp {
		int64_t enteredMs = 0;
		HuntPhase phase = HuntPhase::PREPARING;
		uint32_t scriptId = 0;
	};
	std::unordered_map<uint32_t, HuntPhaseStamp> huntPhaseEnteredMs_;
	std::unordered_map<uint32_t, int64_t> lastHuntStuckWarnMs_;

	// advanceWaypointIdx leftover-ms accumulator (2026-06-10 fix). Was: integer-floor
	// `steps = elapsed_ms / 5000` discarded sub-5s remainders, freezing the index when
	// per-bot elapsed_ms ≈ 100ms (observed virtualTick throughput). Now: accumulate the
	// fractional ms across visits; after 50 visits at 100ms each, advance 1 wp. Per-bot
	// (single key). Leftover bleeds across hunt-phase boundaries (up to 4999ms head-start
	// on first wp of new phase) — bounded approximation; cleared on phase transition in
	// virtualAdvanceHunting end-of-fn. ~4KB at 500 bots. Sonnet-reviewed.
	std::unordered_map<uint32_t, int64_t> waypointLeftoverMs_;

	// Equipment data (loaded from data/bot/authored/equipment.csv)
	// Key = level * 10 + baseVocation (e.g. level 50, voc 1 → 501)
	std::unordered_map<uint32_t, BotEquipment> equipmentData_;

	// ---- BOT_CSV: authored-data load state ----
	// A load failure poisons the engine: every call site constructs a FRESH BotEngine
	// (BotEngineLoader::reload destroys the old one before loadHuntData runs), so there
	// is no previous data to fall back to. Refusing all activation is the loud, safe
	// state — the server stays up and serves logins while an admin fixes the file.
	bool dataPoisoned_ = false;
	std::string dataPoisonReason_;
	int64_t lastPoisonLogMs_ = 0;      // throttles the refusal ERROR to ~1/60s
	int64_t lastGoodDataLoadMs_ = 0;   // OTSYS_TIME() of last committed load
	int64_t lastFailedDataLoadMs_ = 0;
	std::string lastDataLoadError_;
	uint32_t nextScriptId_ = 0;        // meta.csv high-water mark; ids are never reused

	// Set while csvcheck runs a throwaway parse (the /cavebot reload pre-flight). The
	// loaders are the same code either way, so without this every reload would log the
	// full "Loaded N ..." block twice and double the conflict warnings.
	bool csvQuiet_ = false;

	// Canonical serialization of the loaded authored data. Added while the loaders were
	// still MySQL and left UNTOUCHED across the CSV cutover, so the before/after dumps
	// come from identical serialization code — that is what makes the parity gate honest.
	std::string buildAuthoredDataDump() const;

	// ---- BOT_CSV loaders (definitions in bot_data.cpp) ----
	// Each populates a PASSED-IN temporary and throws BotCsvError on any violation;
	// only reloadBotData() commits, and only after ALL of them succeed. No coldBoot or
	// force parameter: every call site constructs a fresh engine (BotEngineLoader::reload
	// destroys the old one first), so there is no previous data to fall back to and no
	// old container to shrink-guard against.
	std::string reloadBotData();
	uint32_t loadMetaCsv();
	void loadHuntScriptsCsv(std::vector<HuntScript>& out, uint32_t nextScriptId);
	void assignPhysicalSpawnGroups(std::vector<HuntScript>& scripts); // #29 bot_data.cpp
	// Rebuilt after the commit, from the world / live registries / config.
	void rebuildDerivedTables();
	void rebuildFidgetItemPool();
	void buildTravelDestinationsCache();

	// ---- BOT_CSV Milestone 2: in-game CSV editing (definitions in bot_csvedit.cpp) ----
	// Both return true if they consumed the command. Edits write the file and STOP —
	// they never call reloadBotData() on the live engine (that would refill containers
	// under running bots and resurrect the currentPOI use-after-free); the admin runs
	// /cavebot reload, exactly as every one of these commands already instructs.
	bool handleCsvEditCommand(const std::string& command, std::string& reply);
	bool handleCsvViewCommand(const std::string& command, std::string& reply);
	bool handleCsvPositionsCommand(const std::string& command, std::string& reply);
	bool handleCsvCheckCommand(const std::string& command, std::string& reply);
	uint32_t csvResolveScriptId(const std::string& name, std::string& err) const;

	// Tick frequency constants
	// 2026-05-27: Adopted Gesior ThaisWar bot's 5Hz tick architecture. At 30+
	// concurrent active bots, the 100ms→200ms tick interval halves per-bot CPU
	// overhead while the modulo cadence constants below preserve the previous
	// wall-clock response times for non-combat work AND match Gesior's exact
	// cadences for combat/healing/walking (see research/gesior/think.lua).
	// Combat scan cadence relaxes 300ms→600ms (Gesior's tested-stable rate at
	// 15-30 active bots in city PvP, no reported jitter).
	static constexpr uint32_t TICK_FREQ_COMBAT = 3;       // every 600ms — Gesior updatePossibleTargets
	static constexpr uint32_t TICK_FREQ_WALKING = 2;      // every 400ms — Gesior idle route step
	static constexpr uint32_t TICK_FREQ_IDLE = 10;        // every 2s    — preserves prior wall-clock
	static constexpr uint32_t TICK_FREQ_IDLE_SCAN = 5;    // every 1s    — preserves prior wall-clock
	static constexpr uint32_t TICK_FREQ_HEAL = 2;         // every 200ms (tick() is a cycleEvent(100)) — Gesior useBestHealing
	static constexpr int32_t ENGINE_TICK_INTERVAL = 200;  // 5Hz, was 10Hz (Gesior parity)

	// Config constants
	static constexpr int32_t PATH_MAX_DIST = 50;
	// The node budget Map::getPathMatchingCond gives the REAL walker. The bot A* pool is 4096;
	// any diagnostic that wants to reproduce live reachability must search with this instead,
	// or it reports routes the bot cannot actually walk.
	static constexpr int32_t STOCK_PATH_MAX_NODES = 512;
	// Bounding-box reach for the wide fallback search. PATH_MAX_DIST=50 is a box around the
	// START, so any target beyond 50 tiles is unreachable by construction, however walkable the
	// route is. The fallback needs a box that actually contains cross-town targets.
	static constexpr int32_t PATH_WIDE_DIST = 200;
	// Above this Chebyshev distance goTo() paths to a straight-line interpolated point instead
	// of the real target. Shared with `/cavebot route` so the diagnostic reports the same chunk
	// target the walker actually aims at.
	static constexpr int32_t CHUNK_DIST = 12;
	static constexpr int32_t WAYPOINT_DIST = 20;
	static constexpr int32_t POI_ARRIVAL_DIST = 3;
	static constexpr int32_t STUCK_THRESHOLD = 5;
	// AdvStone in-dungeon dwell window. Was 300-1800 (5-30 min); reduced to 60-180
	// (1-3 min) so bots visibly cycle through the dungeon rather than appearing stuck.
	static constexpr int32_t POI_DWELL_MIN = 60;
	static constexpr int32_t POI_DWELL_MAX = 180;
	static constexpr int32_t CHAT_CHANCE = 300;
	// ---- Population Scheduler Toggles ----
	// The time-of-day curve is config.lua's botPopulationTimeOfDay (was a constexpr here).
	static constexpr bool POPULATION_RAMP_ENABLED = false;         // false = activate/deactivate all at once (no 2-per-tick limit)

	static constexpr int32_t LOG_INTERVAL = 300;
	static constexpr int32_t HUNT_CHANCE_PER_TICK = 200;
	static constexpr int32_t TRAVEL_CHANCE_PER_TICK = 1000;
	static constexpr int32_t COMBAT_LEASH_DIST = 20;
	static constexpr int32_t HEAL_THRESHOLD_PCT = 75;
	static constexpr int32_t HEAL_EMERGENCY_PCT = 30;        // below this, long-CD emergency heals unlocked
	static constexpr int32_t HEAL_LONG_CD_THRESHOLD_S = 30;  // spells with cd > this are emergency-only (e.g. exura gran ico @ 600s)
	static constexpr int32_t HEAL_COOLDOWN = 1;
	static constexpr int32_t PK_TIMEOUT = 60;
	static constexpr int64_t PK_MAX_DURATION_MIN_MS = 60000;  // #172 per-fight cap, lower bound
	static constexpr int64_t PK_MAX_DURATION_MAX_MS = 360000; // #172 per-fight cap, upper bound
	// Absolute ceiling for an ordinary hunt, measured from huntStartTime. Raised 3600 -> 5400 on
	// 2026-08-05; see the "Absolute hunt ceilings" table above bot_engine_impl.hpp's quest budgets
	// for the arithmetic that forces this value. Two independent reasons:
	//   1. The VIRTUAL sim enforces none of the live per-phase budgets — it just walks the index at
	//      VIRTUAL_MS_PER_WAYPOINT. Joint worst case over the enabled non-quest scripts (2081
	//      "Asura Palace Cave -2", travel_to 131 + travel_from 135 wps) is 1330s of legs + a 2400s
	//      patrol clock + 300s resupply = 4030s. 8 of 220 scripts exceeded 3600 and were therefore
	//      aborted on their FIRST live tick after waking, whatever the bot was doing.
	//   2. The loop-boundary hunt end (doHuntPatrol) deliberately lets PATROLLING run past
	//      huntEndTime by the remainder of the current lap, and PATROLLING is the only phase with
	//      no per-phase clock of its own.
	// COST, stated plainly: a bot genuinely stuck in PATROLLING now squats its spawn reservation
	// for up to 90 min instead of 60. The other four phases are each independently capped at
	// RESUPPLY_TIMEOUT / HUNT_TRAVEL_MAX_MS / LEAVING_PHASE_MAX_MS and are NOT loosened by this.
	static constexpr int32_t HUNT_SAFETY_TIMEOUT = 5400;
	// A party hunt sets huntEndTime from PARTY_HUNT_TIME_MIN/MAX (7200-10800s), which the 3600s
	// hunt ceiling always preempted — so every party hunt died at exactly 1h via
	// abortHunt("safety timeout") and those two constants were dead config. This ceiling is
	// PARTY_HUNT_TIME_MAX + 1800s for TRAVEL_TO + LEAVING + RESUPPLYING. Selected in doHunting on
	// bot.isPartyHuntLeader — followers never reach doHunting at all (state PARTY dispatches to
	// doParty/doPartyHunt), and isPartyHuntLeader is always cleared atomically with partyHuntId.
	static constexpr int32_t PARTY_SAFETY_TIMEOUT = 12600;
	static constexpr int32_t HUNT_HP_STUCK_TIMEOUT = 10; // seconds: abandon target if HP not decreasing
	static constexpr int32_t Z_CHANGE_GRACE_MS = 2000;  // 2s grace: no attack attempts after z-change
	static constexpr int32_t HUNT_STUCK_THRESHOLD = 30;
	static constexpr int32_t PATROL_LOOKAHEAD_DIST = 3;   // Chebyshev tiles for look-ahead matching
	static constexpr int32_t PATROL_LOOKAHEAD_MAX = 8;    // Max waypoints to scan ahead
	static constexpr int32_t HUNT_COOLDOWN_MIN = 600;
	static constexpr int32_t HUNT_COOLDOWN_MAX = 1800;
	// HUNT_TIME_MIN/MAX moved to config (BOT_HUNT_TIME_MIN_SEC/MAX_SEC) on 2026-06-09 so
	// hunt duration can be tuned via config.lua without a rebuild. Read at hunt start in
	// tryStartHunt / virtualTryStartHunt.
	static constexpr int32_t RESUPPLY_TIMEOUT = 300;
	static constexpr int32_t FLEE_DISTANCE = 10;
	static constexpr int32_t PZ_LOCK_DURATION = 900;
	static constexpr int32_t MONSTER_SCAN_RADIUS = 10; // MAP_MAX_VIEW_PORT_X(11) - 1: A* maxSearchDist + partyhunt AOE
	// Per-axis client-viewport half-extents used for combat-detection Spectators::find scans
	// (targeting, threat detection, debug mob list). Set to engine client viewport - 1 so
	// the bot only considers monsters comfortably inside the player's visible screen.
	// If this proves too tight in practice, drop the -1 to match the engine's client viewport.
	static constexpr int32_t MONSTER_SCAN_RADIUS_X = MAP_MAX_CLIENT_VIEW_PORT_X - 1; // 7
	static constexpr int32_t MONSTER_SCAN_RADIUS_Y = MAP_MAX_CLIENT_VIEW_PORT_Y - 1; // 5
	static constexpr int32_t FC_SCAN_RADIUS = 12;
	static constexpr int32_t FC_TIMEOUT = 15;
	// ---- TRUE MULTI-FLOOR tunables (engine constants, hot-reloadable with the .so;
	// deliberately NOT config.lua — retuning must not need a full rebuild) ----
	static constexpr int32_t Z_LEG_MAX = 80; // max same-floor leg between hops (planner radius)
	static constexpr int32_t Z_FC_ENGAGE_DIST = 10; // enter the FC machine when this close to the planned portal
	// #230: a z change this far (Chebyshev) from the stair being stepped is a relocation, not a hop.
	static constexpr int32_t FC_RELOCATED_DIST = 20;
	static constexpr int64_t Z_BLACKLIST_MS = 10 * 60 * 1000; // failed-portal quarantine
	// How long a bot refuses to re-enter the portal it just traversed. Long enough to break a
	// ping-pong, short enough that a genuine there-and-back route is only briefly delayed.
	static constexpr int64_t Z_LAST_PORTAL_GUARD_MS = 60 * 1000;
	// Cell budget for the bounded local BFS that answers the two END legs of a route
	// (start->first portal, last landing->target). Those positions are arbitrary and cannot be
	// pre-labelled, so they get one flood each, memoized per plan call.
	//
	// Must cover a full Z_LEG_MAX-radius disc: (2*80+1)^2 = 25,921 cells worst case. It was
	// first set to 4,000 and that was too small — a 48-tile leg across open Thais streets
	// exhausted it, the ladder to the boat was wrongly reported unreachable, and the planner
	// detoured through a pointless up-then-immediately-down pair of portals to get around a leg
	// it could actually walk. Sized to the real bound now; [ZPLAN_SLOW] reports when a plan
	// exceeds Z_PLAN_SLOW_MS so the cost stays visible.
	static constexpr uint32_t Z_END_LEG_BUDGET = 30000;
	static constexpr int64_t Z_PLAN_SLOW_MS = 25; // warn threshold for one zPlanFullRoute call
	// Flood-cache lifetime and size. Connectivity only changes on a map edit or reload (doors are
	// modelled as passable either way), so the TTL exists to bound staleness and memory, not for
	// correctness. Each entry is at most Z_END_LEG_BUDGET uint64s (~240KB), so the cap bounds the
	// cache at roughly 30MB.
	static constexpr int64_t Z_REACH_TTL_MS = 10 * 60 * 1000;
	static constexpr size_t Z_REACH_CACHE_MAX = 128;
	// Door-bridge search bounds, and how long a bot keeps trying to reach ONE door before
	// abandoning it. The existing s_failedDoors cooldown only covers "reached the door and the
	// open failed" — it does not cover "never got to the door at all", which is precisely the
	// case here, so a separate timeout is required or the bot retries the same door forever.
	static constexpr int32_t Z_DOOR_BRIDGE_RADIUS = 24;
	static constexpr uint32_t Z_DOOR_BRIDGE_BUDGET = 3000;
	static constexpr int64_t Z_DOOR_BRIDGE_TIMEOUT_MS = 10000;
	// guid -> {door tile key, first-attempt time}: the door this bot is currently bridging to.
	std::unordered_map<uint32_t, std::pair<uint64_t, int64_t>> s_doorBridgeAttempt;
	uint32_t s_zDoorBridgeOk = 0, s_zDoorBridgeGiveup = 0;
	// Complex enclosed terrain needs more floor changes than a simple stair pair: the
	// Venore Elves mountain (hunt 402) routes town <-> summit through ~14 portal hops
	// (repeated z7<->z6 ladder hops, a z8 detour, then the summit ladder chain). At 8 the
	// Dijkstra stopped before reaching town, stranding the explorer with return_route_unavailable.
	// Depth stays bounded by the 4096-portal settle budget, hopCost (favours fewer hops) and
	// the per-tick plan deadline, so a larger ceiling widens reach without unbounded cost.
	static constexpr int32_t Z_MAX_HOPS = 16;

	// ---- Autonomous Activity Reroll Config ----
	// All values below are runtime-configurable via config.lua keys (see
	// BOT_SYSTEM_DOCS.md Phase A.2). The static constants
	// here are kept only as named accessors with the canonical defaults; the
	// actual call sites read via g_configManager().getNumber(BOT_*). Changing
	// values requires /reload config (or a server restart).
	// Defaults retained inline so a config-load failure / missing key falls back
	// to the documented values.
	static constexpr int32_t REROLL_IDLE_WEIGHT_POST_ACTIVATION = 5;  // % dwell on first reroll after activation/reload (not config-exposed; constant)

	// Inactive bot position — staging area for inactive bots
	static constexpr Position INACTIVE_POS { 31970, 32283, 7 };

	// ========================================================================
	// #101 per-bot cost watchdog + #40 planner "why" ring (code: bot_debug.cpp)
	// ========================================================================
	// One BotDiag per bots_ slot, indexed like bots_ (append-only, never erased). Resized only at
	// the top of tick() when the population grew, so recording never allocates; a bot outside the
	// vector (before the first tick) simply records nothing.
	enum WhyReason : uint8_t {
		// WR_VOC_MASK (#406): a property of the bot, like level, so not sampled as "interesting".
		WR_DISABLED = 0, WR_NO_PATROL, WR_CATEGORY, WR_VOC_MASK, WR_LEVEL_LOW, WR_LEVEL_HIGH,
		// From here on a rejection is "interesting": the bot could have taken it but for this.
		WR_QUEST_CD, WR_RESERVED, WR_SPAWN_GROUP, WR_PLAYER_CLAIM, WR_REPELLED, WR_DANGER_PARTY, WR_DEATH_AVOID, WR_CANT_HURT,
		WR_SEASON_CLOSED, // #67: the hunt's Mini World Change portal is not on the map today
		WR_POI_ZERO_WEIGHT, WR_POI_VISITED, WR_POI_PZ, WR_POI_CROWDED, WR_POI_LEVEL_GATE,
		WR_COUNT
	};
	enum class WhyWhat : uint8_t { Reroll = 0, Hunt, Poi };
	static constexpr size_t WHY_SAMPLES = 8;
	static constexpr size_t WHY_RING = 6;
	struct WhyRec {
		int64_t atMs = 0;           // 0 = empty slot
		WhyWhat what = WhyWhat::Reroll;
		uint8_t outcome = 0xFF;     // Reroll: ActOutcome
		bool virt = false;          // hibernated bot (virtual twin)
		bool questFallback = false; // Hunt: quest bot fell back to the hunt list
		bool huntCD = false, pz = false;
		uint16_t considered = 0, eligible = 0;
		int16_t w[5] {};            // Reroll: dwell poi hunt party travel
		int16_t roll = 0, total = 0;
		int32_t level = 0;
		uint32_t chosenId = 0;
		char chosen[28] {};         // picked candidate's name (truncated)
		char result[40] {};         // inferred action outcome (hunt end / abort reason)
		uint16_t reasons[WR_COUNT] {};
		struct Cand {
			uint32_t id = 0;
			uint8_t reason = 0;
		};
		Cand sample[WHY_SAMPLES] {};
		uint8_t nSample = 0;
		void reject(uint32_t id, WhyReason r) {
			reasons[r]++;
			if (r >= WR_QUEST_CD && nSample < WHY_SAMPLES) sample[nSample++] = Cand { id, static_cast<uint8_t>(r) };
		}
	};
	struct BotDiag {
		// #101: processBot wall cost (the existing PROCBOT_SLOW timer, now in us).
		float emaUs = 0.0f;       // EMA (alpha 1/8) of one processBot call
		uint64_t winUs = 0;       // sum over the current 60 s window
		uint32_t winCalls = 0;
		uint32_t winMaxUs = 0;
		uint8_t strikes = 0;      // consecutive windows flagged as an outlier
		uint8_t stage = 0;        // 0 none, 1 relocated, 2 rotated out
		// #395: where the window's time went (self time per BotCostBucket), and the 30-min rollup.
		BotCostAcc win {};
		uint64_t rollUs = 0;
		uint32_t rollCalls = 0;
		uint32_t rollWorstWinUs = 0;  // costliest window of the rollup ...
		uint32_t rollWorstHunt = 0;   // ... and the hunt / activity it was in at that window's close
		uint8_t rollWorstCat = 0;
		uint16_t rollFlagged = 0;     // outlier windows this rollup
		uint64_t rollBucketUs[BCB_COUNT] {};
		// #40
		WhyRec why[WHY_RING];
		uint8_t whyHead = 0;      // next slot to write
	};
	std::vector<BotDiag> botDiag_;
	BotDiag* botDiag(const BotState& bot) {
		const auto p = reinterpret_cast<uintptr_t>(&bot);
		const auto b = reinterpret_cast<uintptr_t>(bots_.data());
		if (p < b) return nullptr;
		const size_t i = (p - b) / sizeof(BotState);
		return i < botDiag_.size() && i < bots_.size() && &bots_[i] == &bot ? &botDiag_[i] : nullptr;
	}
	// #101
	static constexpr int64_t BOTCOST_WINDOW_MS = 60000;
	static constexpr uint64_t BOTCOST_OUTLIER_MIN_US = 250000; // >= 250 ms of processBot per minute ...
	static constexpr uint64_t BOTCOST_OUTLIER_RATIO = 10;      // ... and >= 10x the median awake bot
	static constexpr uint8_t BOTCOST_STRIKES_TO_ACT = 2;       // flagged this many windows in a row
	bool botCostAct_ = false;      // `/cavebot botcost act on|off`: runtime switch, default off
	int64_t botCostWinStartMs_ = 0;
	uint64_t botCostTickWorstUs_ = 0;
	uint32_t botCostTickWorstGuid_ = 0;
	struct BotCostStats {
		uint64_t windows = 0, flagged = 0, relocated = 0, rotated = 0, held = 0;
	} botCostStats_;
	std::vector<uint64_t> botCostScratch_; // median scratch; reserved once
	std::string botCostLastLine_;          // last window summary, for `botcost status`
	// #395: processBot time by the state (HUNTING: by hunt phase) the call STARTED in. Exact, per call.
	// Keys: the first 9 BotAIState values, then 9 + hunt phase (5), then the residents; key 7 (HUNTING itself) stays 0.
	static constexpr size_t BOTCOST_STATE_KEYS = 15;
	static const char* botCostStateKeyName(uint8_t key);
	static uint8_t botCostStateKey(const BotState& b) {
		const auto st = static_cast<uint8_t>(b.state);
		if (b.state == BotAIState::HUNTING) {
			return static_cast<uint8_t>(9 + std::min<uint8_t>(static_cast<uint8_t>(b.huntPhase), 4));
		}
		if (b.state == BotAIState::RESIDENT) {
			return 14;
		}
		return st < 9 ? st : 0;
	}
	uint64_t botCostStateUs_[BOTCOST_STATE_KEYS] {}; // this window
	BotCostAcc botCostCall_ {};          // per-call scratch the scopes write into (s_botCostAcc)
	BotCostAcc botCostTickWorstAcc_ {};  // the buckets of this tick's costliest call, for slow_tick
	static constexpr int64_t BOTCOST_ROLLUP_MS = 30 * 60 * 1000;
	static constexpr size_t BOTCOST_CATS = 20; // activity categories (kBotCostCatNames, bot_debug.cpp)
	struct BotCostRoll {
		int64_t startMs = 0;
		uint64_t windows = 0, emptyWindows = 0, sampledSum = 0, totalUs = 0, calls = 0, scopes = 0, flagged = 0, slowTicks = 0;
		uint64_t bucketUs[BCB_COUNT] {};
		uint64_t stateUs[BOTCOST_STATE_KEYS] {};
		uint64_t catUs[BOTCOST_CATS] {};
		uint32_t catBotWin[BOTCOST_CATS] {};
		std::unordered_map<uint32_t, uint64_t> huntUs; // hunt id -> processBot us (filled at window close, never per call)
	} botCostRoll_;
	double botCostClockNs_ = 0.0;        // measured cost of one botMonoUs() read (botCostCalibrate)
	std::string botCostLastRollup_;      // last rollup header, for `botcost status`
	void noteBotCost(BotDiag& d, uint32_t guid, uint64_t us, const BotCostAcc* call) {
		d.winUs += us;
		d.winCalls++;
		const uint32_t us32 = us > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(us);
		if (us32 > d.winMaxUs) d.winMaxUs = us32;
		d.emaUs += (static_cast<float>(us) - d.emaUs) * 0.125f;
		if (call) d.win.add(*call);
		if (us > botCostTickWorstUs_) {
			botCostTickWorstUs_ = us;
			botCostTickWorstGuid_ = guid;
			botCostTickWorstAcc_ = call ? *call : BotCostAcc {};
		}
	}
	void botCostWindow(int64_t nowMs);
	void botCostRollup(int64_t nowMs);
	void botCostCalibrate();
	// #395: the reason fields: state, phase, hunt, activity, position, watched/pinned, and the top
	// buckets of `acc`. `perCall`: bucket values in us (slow_tick, one call) instead of ms (a window).
	std::string botCostWhy(const BotState& b, const BotCostAcc& acc, bool perCall);
	uint8_t botCostCategory(const BotState& b);
	const char* botCostRelocate(BotState& bot);   // nullptr = done, else the hold reason
	std::string botCostCommand(const std::string& args);
	// #40
	WhyRec* whyBegin(const BotState& bot, WhyWhat what);
	void whyNoteHuntEnd(const BotState& bot, const char* how, std::string_view reason);
	std::string whyReport(const BotState& bot, std::string_view filter);

	// Static data
	const std::unordered_map<uint32_t, std::vector<BotPOI>>& getCityPOIs();
	void loadCityPOIsCsv(std::unordered_map<uint32_t, std::vector<BotPOI>>& out);
	static const std::unordered_map<uint32_t, uint8_t>& getCityWalkZ();
	void loadTravelPositionsCsv(
		std::unordered_map<uint32_t, std::vector<std::pair<Position, std::string>>>& outPositions,
		std::unordered_map<uint32_t, std::string>& outNames);
	std::pair<Position, std::string> getTravelPosition(uint32_t townId) const;
	// #420: NPC travel keywords (see npcTravelKeywords_). npcTravelKeywordFor: the keyword `npcName` serves
	// for `destTownId` (its passage lands on one of that town's travel positions, else nearest that town),
	// "" when it serves none. travelDockNpc: the NPC by `dock` (within 5 tiles, same floor) that serves the
	// destination, else the nearest NPC there; `keyword` gets the served keyword or "".
	void loadNpcTravelKeywordsCsv(std::unordered_map<std::string, std::vector<std::pair<std::string, Position>>>& out);
	std::string npcTravelKeywordFor(const std::string& npcName, uint32_t destTownId) const;
	std::shared_ptr<Npc> travelDockNpc(const Position& dock, uint32_t destTownId, std::string& keyword) const;
	// #244: the journey's arrival POI ("boat"/"carpet"). s_travelDestPOI is process memory, so a bot
	// restored mid-journey after a restart has none; it is then read off the bot's position (the
	// POI of its town's nearest travel position) and stored, instead of assuming "boat".
	std::string travelArrivalPOI(const BotState& bot, const char* side);
	// #270: the travel position ("dock") of a town nearest to `at`, by Chebyshev + 50 per floor (the
	// metric travelArrivalPOI uses). found=false when the town has no travel position.
	struct TravelDockHit {
		Position pos;
		std::string poi = "boat";
		int32_t cheb = INT32_MAX;
		int32_t floors = 0;
		bool found = false;
	};
	TravelDockHit nearestTravelDock(uint32_t townId, const Position& at) const;
	const std::unordered_map<uint32_t, std::vector<uint32_t>>& getTravelDestinations();
	int getPOIWeight(POIType type) const;
	// Player-proximity weighting helpers (2026-06-15) — definitions follow refreshAnchorsIfStale.
	int32_t minChebToAnchor(const Position& p) const;
	int32_t proximityBonus(int32_t minCheb) const;
	// #303: both measure to the anchors that may attract `guid` (proxBiasCheb); camOut = that anchor's camera id.
	int32_t sampledMinChebForScript(const HuntScript& s, uint32_t guid = 0, uint32_t* camOut = nullptr) const;
	int32_t minChebToTown(uint32_t townId, uint32_t guid = 0, uint32_t* camOut = nullptr);
	static size_t weightedPick(const std::vector<int32_t>& w);
	void recordProxSelection(int32_t chosenDist, const char* kind, uint32_t guid, const std::string& pick);
	static const std::vector<RealHealSpell>& getHealSpells(uint8_t baseVoc);
};
