/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019-2024 OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

// #6 per-waypoint ranking. Every authored waypoint a bot passes, gets stuck at, skips, is teleported
// past, or fails a floor change / door at is counted here, so a data bug shows up as "hunt X wp Y fails
// 40 %" from live play instead of a journal grep. MySQL telemetry (bot_nav_events) is off by default and
// only counts per script, town and route type; nothing here touches the DB.
//
// Keys. A hunt waypoint is (script id, phase, index within the phase): the index is the row's order in
// data/bot/authored/hunt_waypoints/<id>.csv among that phase's rows, which is how bot_data.cpp loads it.
// A city-route waypoint is keyed by its POSITION: route lists are spliced (BOT_ROUTE_SPLICE) and chained
// (multi-hop) at load, and several code paths build a route list of their own, so an index there is
// not a CSV row. The town stored with a route slot is the bot's town when the slot was made (display
// and the `route <town>` filter only). Planner legs (PLEG / ZLEG) are generated, not authored: not counted.
//
// Events. PASS = the walker reached the waypoint (incl. a teleport row, a grace floor-change arrival, a
// Z-REDIRECT "already through"). STUCK = WP_RECOVER, or the route's no-progress abort. SKIP = the per-wp
// timeout, the path-fail skip (incl. an unreachable stair), the other-component (WP_ORACLE) run. OFFFLOOR
// = the z-mismatch skip, the off-floor resume and skip run (WP_OFFFLOOR). TELEPORT = the hunt-entry
// bridge, the travel_to timeout jump, the no-travel_to patrol jump, the [TRAVEL_LOOP] rescue. FC_FAIL /
// DOOR_FAIL = the FC machine's / the door helpers' failure verdicts, charged to the bot's current
// authored cursor (wpRankCursor). A run of skipped waypoints is charged to the cursor waypoint only.
//
// Live vs virtual. The virtual twin walks 1 waypoint / 5 s and never fails, so it contributes passes
// only, counted apart (vpass). The ranking reads live counters only: visits = pass + failures.
//
// Cost. Nothing runs per tick: one hash + 1-2 probes per event (a waypoint pass is the common one,
// ~1 per awake walking bot per 1-5 s, plus 1 per hibernated walker per 5 s). Table: 131072 x 40 B =
// 5.2 MB of all-zero static storage (.bss: not in the .so file, pages committed only once written), no
// allocation. The rollup scans it once per 30 min.
//
// #413: sized for every authored row (~43.5k hunt rows + ~27k city-route rows), because the twin's passes
// alone filled the old 32768-slot table's 50 % virtual share in ~30 min at normal population (`vdropped`
// 10774 by 60 min). And virtual-only slots AGE OUT: once virtual passes start dropping, the 60 s check
// (wpRankRollupTick) rebuilds the table without the slots that hold no live counter (pass 0, no failure),
// at most once per WPR_AGEOUT_MIN_MS. A virtual-only slot carries no ranking data (the ranking reads live
// counters only), so the only loss is that row's `vpass` context. `[WP_RANK] ageout` logs each rebuild.
//
// State is private to this TU (an anonymous namespace): no other TU reads it, so it is not an `inline`
// header global. It lives and dies with the .so, like every engine counter.

#include "creatures/players/bot/bot_engine_impl.hpp"

namespace {

constexpr size_t WPR_CAP = 131072; // power of two (#413: was 32768)
constexpr size_t WPR_MAX_PROBE = 64;
constexpr size_t WPR_LIVE_FILL = WPR_CAP / 8 * 7; // a live event may add a slot until 87.5 % full
constexpr size_t WPR_VIRT_FILL = WPR_CAP / 8 * 5; // a virtual pass only until 62.5 %: live keys keep room
constexpr int64_t WPR_AGEOUT_MIN_MS = 10 * 60 * 1000; // #413: at most one virtual-only age-out per 10 min
constexpr int64_t WPR_ROLLUP_MS = 30 * 60 * 1000;
constexpr uint32_t WPR_MIN_VISITS = 5; // live pass + failures; a waypoint that ALWAYS fails has 0 passes
constexpr size_t WPR_TOP_LOG = 10;
constexpr size_t WPR_TOP_CMD = 20;
constexpr size_t WPR_TOP_MAX = 40;
constexpr size_t WPR_VIRT_MAX_STEP = 64; // passes one virtual advance may count
constexpr uint8_t WPR_HUNT = 1;
constexpr uint8_t WPR_ROUTE = 2;
constexpr uint8_t WPR_TYPE_UNKNOWN = 0; // slot type = WaypointType + 1, so an all-zero slot is "empty"
constexpr size_t WPR_NEV = 6; // STUCK .. DOOR_FAIL
// s_wprTot slots: 0 = pass, 1..6 = the failure events, 7 = virtual pass.
constexpr size_t WPR_TOT_VPASS = 7;
constexpr size_t WPR_NTOT = 8;

struct WpRankSlot {
	uint64_t key = 0; // 0 = empty; bits 60-63 = kind (never 0 for a used slot)
	uint32_t pass = 0; // live
	uint32_t vpass = 0; // virtual twin
	uint16_t ev[WPR_NEV] {}; // stuck, skip, offfloor, teleport, fc_fail, door_fail (saturating)
	uint16_t x = 0;
	uint16_t y = 0;
	uint8_t z = 0;
	uint8_t type = WPR_TYPE_UNKNOWN; // WaypointType + 1
	uint16_t town = 0;
};
static_assert(sizeof(WpRankSlot) == 40);

uint8_t wprType(WaypointType t) {
	return static_cast<uint8_t>(static_cast<uint8_t>(t) + 1);
}

WpRankSlot s_wpr[WPR_CAP];
size_t s_wprUsed = 0;
uint64_t s_wprDropped = 0; // live events with no slot (table full / probe limit)
uint64_t s_wprVDropped = 0; // virtual passes with no slot (by design past WPR_VIRT_FILL)
uint64_t s_wprTot[WPR_NTOT] {};
uint64_t s_wprTotAtRollup[WPR_NTOT] {};
int64_t s_wprSinceMs = 0; // first event / reset
int64_t s_wprLastRollupMs = 0;
int64_t s_wprLastAgeOutMs = 0; // #413
uint64_t s_wprVDroppedAtAgeOut = 0; // #413: vdropped when the last age-out ran (a rise = the twin is dropping again)
uint64_t s_wprAgeOuts = 0;
uint64_t s_wprAgedSlots = 0;

uint8_t wprKind(uint64_t key) {
	return static_cast<uint8_t>(key >> 60);
}
uint8_t wprPhase(uint64_t key) {
	return static_cast<uint8_t>((key >> 56) & 0xF);
}
uint32_t wprHuntId(uint64_t key) {
	return static_cast<uint32_t>((key >> 16) & 0xFFFFFFFFULL);
}
uint16_t wprHuntIdx(uint64_t key) {
	return static_cast<uint16_t>(key & 0xFFFF);
}

// The CSV's own phase names, so a journal line greps straight into hunt_waypoints/<id>.csv.
const char* wprPhaseName(uint8_t phase) {
	switch (phase) {
		case 1: return "travel_to";
		case 2: return "hunt_patrol";
		case 3: return "travel_from";
		default: return "?";
	}
}

// followWaypoints' logPrefix -> kind + phase (HuntPhase numbering). 0 = not an authored route.
uint8_t wprSite(std::string_view prefix, uint8_t& phase) {
	phase = 0;
	if (prefix == "PATROL") {
		phase = 2;
		return WPR_HUNT;
	}
	if (prefix == "TRAVEL_TO") {
		phase = 1;
		return WPR_HUNT;
	}
	if (prefix == "LEAVING") {
		phase = 3;
		return WPR_HUNT;
	}
	if (prefix == "ROUTE") {
		return WPR_ROUTE;
	}
	return 0;
}

uint64_t wprMix(uint64_t k) {
	k ^= k >> 33;
	k *= 0xff51afd7ed558ccdULL;
	k ^= k >> 33;
	k *= 0xc4ceb9fe1a85ec53ULL;
	k ^= k >> 33;
	return k;
}

WpRankSlot* wprSlot(uint64_t key, size_t fillCap) {
	size_t h = static_cast<size_t>(wprMix(key)) & (WPR_CAP - 1);
	for (size_t i = 0; i < WPR_MAX_PROBE; ++i, h = (h + 1) & (WPR_CAP - 1)) {
		WpRankSlot& s = s_wpr[h];
		if (s.key == key) {
			return &s;
		}
		if (s.key == 0) {
			if (s_wprUsed >= fillCap) {
				return nullptr;
			}
			s.key = key;
			++s_wprUsed;
			return &s;
		}
	}
	return nullptr;
}

void wprNote(uint8_t kind, uint8_t phase, uint32_t id, size_t idx, const Position& pos, uint8_t type, uint32_t town,
             uint8_t ev, bool virt) {
	if (s_wprSinceMs == 0) {
		s_wprSinceMs = OTSYS_TIME();
	}
	uint64_t key = 0;
	if (kind == WPR_HUNT) {
		if (id == 0 || idx > 0xFFFF) {
			return;
		}
		key = (uint64_t { WPR_HUNT } << 60) | (uint64_t { phase & 0xFu } << 56) | (uint64_t { id } << 16) | idx;
	} else {
		if (pos.x == 0) {
			return;
		}
		key = (uint64_t { WPR_ROUTE } << 60) | (uint64_t { pos.z } << 32) | (uint64_t { pos.x } << 16) | pos.y;
	}
	WpRankSlot* s = wprSlot(key, virt ? WPR_VIRT_FILL : WPR_LIVE_FILL);
	if (!s) {
		++(virt ? s_wprVDropped : s_wprDropped);
		return;
	}
	if (s->x == 0) {
		s->x = pos.x;
		s->y = pos.y;
		s->z = pos.z;
		s->town = static_cast<uint16_t>(std::min<uint32_t>(town, 0xFFFF));
	}
	if (s->type == WPR_TYPE_UNKNOWN) {
		s->type = type; // a route slot made by a rescue (no row at hand) learns its type from the next pass
	}
	if (virt) {
		++s->vpass;
		++s_wprTot[WPR_TOT_VPASS];
		return;
	}
	if (ev == 0) {
		++s->pass;
		++s_wprTot[0];
		return;
	}
	const size_t e = std::min<size_t>(ev, WPR_NEV) - 1;
	if (s->ev[e] < UINT16_MAX) {
		++s->ev[e];
	}
	++s_wprTot[1 + e];
}

uint32_t wprFails(const WpRankSlot& s) {
	uint32_t f = 0;
	for (const uint16_t v : s.ev) {
		f += v;
	}
	return f;
}

// #413: drop every slot that holds no live counter and re-insert the rest (linear probing has no cheap
// delete, so the table is rebuilt). Runs from the 60 s rollup check, never per event. Returns the slots dropped.
size_t wprAgeOutVirtualOnly() {
	std::vector<WpRankSlot> keep;
	keep.reserve(s_wprUsed);
	for (const WpRankSlot& s : s_wpr) {
		if (s.key != 0 && (s.pass > 0 || wprFails(s) > 0)) {
			keep.push_back(s);
		}
	}
	const size_t had = s_wprUsed;
	std::fill(std::begin(s_wpr), std::end(s_wpr), WpRankSlot {});
	s_wprUsed = 0;
	for (const WpRankSlot& k : keep) {
		if (WpRankSlot* s = wprSlot(k.key, WPR_CAP)) {
			*s = k;
		}
	}
	return had - std::min(had, s_wprUsed);
}

struct WprPick {
	size_t slot = 0;
	uint32_t permille = 0;
	uint32_t fails = 0;
	uint32_t visits = 0;
};

// Worse first: higher failure share, then more failures, then more visits.
bool wprWorse(const WprPick& a, const WprPick& b) {
	if (a.permille != b.permille) {
		return a.permille > b.permille;
	}
	if (a.fails != b.fails) {
		return a.fails > b.fails;
	}
	return a.visits > b.visits;
}

} // namespace

void BotEngine::wpRankFollow(const BotState& bot, const std::string& prefix, const std::vector<Waypoint>& wps,
                             size_t idx, WpRankEv ev) {
	if (idx >= wps.size()) {
		return;
	}
	uint8_t phase = 0;
	const uint8_t kind = wprSite(prefix, phase);
	if (kind == 0 || (phase == 3 && bot.isRecoveryRoute)) {
		return; // a recovery route rides the LEAVING walker but is not the script's travel_from
	}
	wprNote(kind, phase, kind == WPR_HUNT ? bot.huntScriptId : 0, idx, wps[idx].pos,
		wprType(wps[idx].type), bot.townId, static_cast<uint8_t>(ev), false);
}

void BotEngine::wpRankHunt(uint32_t scriptId, HuntPhase phase, const std::vector<Waypoint>& wps, size_t idx,
                           WpRankEv ev) {
	if (idx >= wps.size()) {
		return;
	}
	wprNote(WPR_HUNT, static_cast<uint8_t>(phase), scriptId, idx, wps[idx].pos, wprType(wps[idx].type), 0,
		static_cast<uint8_t>(ev), false);
}

void BotEngine::wpRankCursor(const BotState& bot, WpRankEv ev) {
	if (bot.state == BotAIState::HUNTING && bot.huntTargetId == 0) {
		const HuntPhase ph = bot.huntPhase;
		if (ph == HuntPhase::TRAVEL_TO || ph == HuntPhase::PATROLLING || (ph == HuntPhase::LEAVING && !bot.isRecoveryRoute)) {
			for (const auto& s : huntScripts_) {
				if (s.id != bot.huntScriptId) {
					continue;
				}
				const auto& wps = ph == HuntPhase::TRAVEL_TO ? s.travelToWaypoints
					: ph == HuntPhase::PATROLLING            ? s.patrolWaypoints
					                                         : s.travelFromWaypoints;
				wpRankHunt(s.id, ph, wps, bot.huntWaypointIdx, ev);
				return;
			}
			return;
		}
	}
	if (bot.followingCityRoute && bot.cityRouteIdx < bot.cityRouteWps.size()) {
		const Waypoint& w = bot.cityRouteWps[bot.cityRouteIdx];
		wprNote(WPR_ROUTE, 0, 0, 0, w.pos, wprType(w.type), bot.townId, static_cast<uint8_t>(ev), false);
	}
}

void BotEngine::wpRankRoutePos(const BotState& bot, const Position& pos, WpRankEv ev) {
	wprNote(WPR_ROUTE, 0, 0, 0, pos, WPR_TYPE_UNKNOWN, bot.townId, static_cast<uint8_t>(ev), false);
}

void BotEngine::wpRankVirtual(const BotState& bot, const char* site, const std::vector<Waypoint>& wps, size_t from,
                              size_t to) {
	uint8_t phase = 0;
	const uint8_t kind = wprSite(site, phase);
	if (kind == 0 || to <= from) {
		return;
	}
	const size_t end = std::min({ to, wps.size(), from + WPR_VIRT_MAX_STEP });
	for (size_t i = from; i < end; ++i) {
		wprNote(kind, phase, kind == WPR_HUNT ? bot.huntScriptId : 0, i, wps[i].pos, wprType(wps[i].type),
			bot.townId, 0, true);
	}
}

namespace {

struct WprFilter {
	uint8_t kind = 0; // 0 = all
	uint32_t id = 0; // hunt: script id; route: town (0 = any)
};

bool wprMatches(const WpRankSlot& s, const WprFilter& f) {
	if (f.kind == 0) {
		return true;
	}
	if (wprKind(s.key) != f.kind) {
		return false;
	}
	if (f.kind == WPR_HUNT) {
		return wprHuntId(s.key) == f.id;
	}
	return f.id == 0 || s.town == f.id;
}

// The ranking: up to `topN` slots with failures and >= minVisits live visits, worst first.
size_t wprRank(const WprFilter& f, uint32_t minVisits, size_t topN, WprPick (&out)[WPR_TOP_MAX], size_t& eligible) {
	size_t n = 0;
	eligible = 0;
	topN = std::min(topN, WPR_TOP_MAX);
	for (size_t i = 0; i < WPR_CAP; ++i) {
		const WpRankSlot& s = s_wpr[i];
		if (s.key == 0 || !wprMatches(s, f)) {
			continue;
		}
		const uint32_t fails = wprFails(s);
		const uint32_t visits = s.pass + fails;
		if (fails == 0 || visits < minVisits) {
			continue;
		}
		++eligible;
		const WprPick p { i, static_cast<uint32_t>(uint64_t { fails } * 1000 / visits), fails, visits };
		if (n == topN && !wprWorse(p, out[n - 1])) {
			continue;
		}
		size_t at = n < topN ? n++ : n - 1;
		while (at > 0 && wprWorse(p, out[at - 1])) {
			out[at] = out[at - 1];
			--at;
		}
		out[at] = p;
	}
	return n;
}

} // namespace

std::string BotEngine::wpRankCommand(const std::string& args) {
	std::istringstream in(args);
	std::string verb;
	in >> verb;
	std::ranges::transform(verb, verb.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

	auto findScript = [this](uint32_t id) -> const HuntScript* {
		for (const auto& s : huntScripts_) {
			if (s.id == id) {
				return &s;
			}
		}
		return nullptr;
	};
	auto phaseSize = [](const HuntScript* sc, uint8_t phase) -> size_t {
		if (!sc) {
			return 0;
		}
		return phase == 1 ? sc->travelToWaypoints.size() : phase == 2 ? sc->patrolWaypoints.size() : sc->travelFromWaypoints.size();
	};
	auto typeName = [](uint8_t t) -> const char* {
		return t == WPR_TYPE_UNKNOWN ? "?" : waypointTypeName(static_cast<WaypointType>(t - 1));
	};

	if (verb == "reset") {
		const size_t had = s_wprUsed;
		std::fill(std::begin(s_wpr), std::end(s_wpr), WpRankSlot {});
		s_wprUsed = 0;
		s_wprDropped = s_wprVDropped = 0;
		s_wprVDroppedAtAgeOut = 0;
		s_wprLastAgeOutMs = 0;
		s_wprAgeOuts = s_wprAgedSlots = 0;
		std::fill(std::begin(s_wprTot), std::end(s_wprTot), 0);
		std::fill(std::begin(s_wprTotAtRollup), std::end(s_wprTotAtRollup), 0);
		s_wprSinceMs = OTSYS_TIME();
		g_logger().info("[WP_RANK] reset slots={}", had);
		return fmt::format("wprank: reset ({} waypoint slot(s) cleared)", had);
	}

	if (verb == "dump") {
		std::string body = "kind,id,phase,wp,wps,x,y,z,type,town,pass,stuck,skip,offfloor,teleport,fc_fail,door_fail,vpass,fail_pct,name\n";
		size_t rows = 0;
		for (const WpRankSlot& s : s_wpr) {
			if (s.key == 0) {
				continue;
			}
			const uint32_t fails = wprFails(s);
			const uint32_t visits = s.pass + fails;
			const double pct = visits ? 100.0 * fails / visits : 0.0;
			if (wprKind(s.key) == WPR_HUNT) {
				const HuntScript* sc = findScript(wprHuntId(s.key));
				body += fmt::format("hunt,{},{},{},{},", wprHuntId(s.key), wprPhaseName(wprPhase(s.key)),
					wprHuntIdx(s.key) + 1, phaseSize(sc, wprPhase(s.key)));
				body += fmt::format("{},{},{},{},{},{},{},{},{},{},{},{},{},{:.1f},{}\n", s.x, s.y, s.z, typeName(s.type), s.town,
					s.pass, s.ev[0], s.ev[1], s.ev[2], s.ev[3], s.ev[4], s.ev[5], s.vpass, pct, botCsvField(sc ? sc->name : std::string()));
			} else {
				body += fmt::format("route,{},,,,{},{},{},{},{},{},{},{},{},{},{},{},{},{:.1f},\n", s.town, s.x, s.y, s.z,
					typeName(s.type), s.town, s.pass, s.ev[0], s.ev[1], s.ev[2], s.ev[3], s.ev[4], s.ev[5], s.vpass, pct);
			}
			++rows;
		}
		std::error_code ec;
		std::filesystem::create_directories("data/bot/dumps", ec);
		const std::string path = fmt::format("data/bot/dumps/wprank_{}.csv", static_cast<int64_t>(std::time(nullptr)));
		std::string err;
		if (!botCsvAtomicWrite(path, body, err)) {
			return fmt::format("wprank dump FAILED: {}", err);
		}
		g_logger().info("[WP_RANK] dump rows={} path={}", rows, path);
		return fmt::format("wprank: dumped {} waypoint row(s) to {} (tools/botnavsim/wprank.py --csv {})", rows, path, path);
	}

	WprFilter f;
	uint32_t minVisits = WPR_MIN_VISITS;
	size_t topN = WPR_TOP_CMD;
	if (verb == "hunt" || verb == "route") {
		int64_t id = -1;
		if (!(in >> id) || id < 0 || id > UINT32_MAX) {
			return "usage: wprank [hunt <script id>|route <town id>|reset|dump]";
		}
		f.kind = verb == "hunt" ? WPR_HUNT : WPR_ROUTE;
		f.id = static_cast<uint32_t>(id);
		minVisits = 1; // one script / one town: show every waypoint that failed at all
		topN = WPR_TOP_MAX;
	} else if (!verb.empty()) {
		return "usage: wprank [hunt <script id>|route <town id>|reset|dump]";
	}

	std::string out;
	WprPick picks[WPR_TOP_MAX];
	size_t eligible = 0;
	const size_t n = wprRank(f, minVisits, topN, picks, eligible);
	out += fmt::format("wprank{}: {} of {} ranked waypoint(s) (min visits {}), slots={}/{} since={}m live pass={} "
	                   "stuck={} skip={} offfloor={} tp={} fc={} door={} | virtual pass={} | dropped={} vdropped={}",
		f.kind == WPR_HUNT ? fmt::format(" hunt {}", f.id) : (f.kind == WPR_ROUTE ? fmt::format(" route town {}", f.id) : std::string()),
		n, eligible, minVisits, s_wprUsed, WPR_CAP, s_wprSinceMs ? (OTSYS_TIME() - s_wprSinceMs) / 60000 : 0, s_wprTot[0],
		s_wprTot[1], s_wprTot[2], s_wprTot[3], s_wprTot[4], s_wprTot[5], s_wprTot[6], s_wprTot[WPR_TOT_VPASS], s_wprDropped,
		s_wprVDropped);
	for (size_t i = 0; i < n; ++i) {
		const WpRankSlot& s = s_wpr[picks[i].slot];
		out += '\n';
		if (wprKind(s.key) == WPR_HUNT) {
			const HuntScript* sc = findScript(wprHuntId(s.key));
			out += fmt::format("#{} hunt={} phase={} wp={}/{} at=({},{},{}) type={}", i + 1, wprHuntId(s.key),
				wprPhaseName(wprPhase(s.key)), wprHuntIdx(s.key) + 1, phaseSize(sc, wprPhase(s.key)), s.x, s.y, s.z,
				typeName(s.type));
		} else {
			out += fmt::format("#{} route town={} at=({},{},{}) type={}", i + 1, s.town, s.x, s.y, s.z, typeName(s.type));
		}
		out += fmt::format(" fail={}% visits={} pass={} stuck={} skip={} offfloor={} tp={} fc={} door={} vpass={}",
			picks[i].permille / 10, picks[i].visits, s.pass, s.ev[0], s.ev[1], s.ev[2], s.ev[3], s.ev[4], s.ev[5], s.vpass);
		if (wprKind(s.key) == WPR_HUNT) {
			if (const HuntScript* sc = findScript(wprHuntId(s.key))) {
				out += fmt::format(" name='{}'", sc->name);
			}
		}
	}
	return out;
}

void BotEngine::wpRankRollupTick() {
	const int64_t now = OTSYS_TIME();
	// #413: age out the virtual-only slots once the twin's passes start dropping (checked every 60 s).
	if (s_wprVDropped > s_wprVDroppedAtAgeOut && now - s_wprLastAgeOutMs >= WPR_AGEOUT_MIN_MS) {
		const size_t before = s_wprUsed;
		const size_t evicted = wprAgeOutVirtualOnly();
		s_wprLastAgeOutMs = now;
		s_wprVDroppedAtAgeOut = s_wprVDropped;
		++s_wprAgeOuts;
		s_wprAgedSlots += evicted;
		g_logger().info("[WP_RANK] ageout evicted={} kept={} before={} cap={} vdropped={} ageouts={} aged_total={}",
			evicted, s_wprUsed, before, WPR_CAP, s_wprVDropped, s_wprAgeOuts, s_wprAgedSlots);
	}
	if (s_wprLastRollupMs == 0) {
		s_wprLastRollupMs = now;
		return;
	}
	if (now - s_wprLastRollupMs < WPR_ROLLUP_MS) {
		return;
	}
	const int64_t windowMin = (now - s_wprLastRollupMs) / 60000;
	s_wprLastRollupMs = now;

	WprPick picks[WPR_TOP_MAX];
	size_t eligible = 0;
	const size_t n = wprRank(WprFilter {}, WPR_MIN_VISITS, WPR_TOP_LOG, picks, eligible);
	uint64_t win[WPR_NTOT];
	uint64_t winFails = 0;
	for (size_t i = 0; i < WPR_NTOT; ++i) {
		win[i] = s_wprTot[i] - s_wprTotAtRollup[i];
		if (i >= 1 && i <= WPR_NEV) {
			winFails += win[i];
		}
		s_wprTotAtRollup[i] = s_wprTot[i];
	}
	// Totals are since load (or `wprank reset`); win= is the last window. Rows carry cumulative counters,
	// so the newest rollup of a run supersedes the older ones (wprank.py relies on that).
	g_logger().info("[WP_RANK] top={} ranked={} since={}m slots={}/{} dropped={} vdropped={} ageouts={} live pass={} stuck={} skip={} "
	                "offfloor={} tp={} fc={} door={} virtual pass={} | win={}m pass={} fails={} vpass={}",
		n, eligible, s_wprSinceMs ? (now - s_wprSinceMs) / 60000 : 0, s_wprUsed, WPR_CAP, s_wprDropped, s_wprVDropped, s_wprAgeOuts,
		s_wprTot[0], s_wprTot[1], s_wprTot[2], s_wprTot[3], s_wprTot[4], s_wprTot[5], s_wprTot[6], s_wprTot[WPR_TOT_VPASS],
		windowMin, win[0], winFails, win[WPR_TOT_VPASS]);
	for (size_t i = 0; i < n; ++i) {
		const WpRankSlot& s = s_wpr[picks[i].slot];
		std::string head;
		std::string name;
		if (wprKind(s.key) == WPR_HUNT) {
			const uint32_t id = wprHuntId(s.key);
			size_t size = 0;
			for (const auto& sc : huntScripts_) {
				if (sc.id == id) {
					const uint8_t ph = wprPhase(s.key);
					size = ph == 1 ? sc.travelToWaypoints.size() : ph == 2 ? sc.patrolWaypoints.size() : sc.travelFromWaypoints.size();
					name = sc.name;
					break;
				}
			}
			head = fmt::format("hunt={} phase={} wp={}/{}", id, wprPhaseName(wprPhase(s.key)), wprHuntIdx(s.key) + 1, size);
		} else {
			head = fmt::format("route town={}", s.town);
		}
		g_logger().info("[WP_RANK] #{} {} at=({},{},{}) type={} fail={}% visits={} pass={} stuck={} skip={} offfloor={} "
		                "tp={} fc={} door={} vpass={}{}",
			i + 1, head, s.x, s.y, s.z, s.type == WPR_TYPE_UNKNOWN ? "?" : waypointTypeName(static_cast<WaypointType>(s.type - 1)),
			picks[i].permille / 10, picks[i].visits, s.pass, s.ev[0], s.ev[1], s.ev[2], s.ev[3], s.ev[4], s.ev[5], s.vpass,
			name.empty() ? std::string() : fmt::format(" name='{}'", name));
	}
}
