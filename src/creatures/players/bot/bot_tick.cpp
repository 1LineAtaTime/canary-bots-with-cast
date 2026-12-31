/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

// ============================================================================
// bot_tick.cpp — main tick, per-bot dispatch, IDLE/DWELLING, v2 virtual sim, floor changes
//
// BOT_NAV_REALISM Phase 12 module split. Compiles into the SAME libbot_engine.so
// as bot_engine.cpp, so /cavebot reload is unchanged. Shared includes, engine-local
// types and the BotEngine class declaration all live in bot_engine_impl.hpp.
//
// Assembled from several disjoint ranges of bot_engine.cpp, kept in their original
// top-to-bottom order. Every range reported zero inbound AND zero outbound symbols
// from tools/botnavsim/module_promote.py before any of them was carved.
// ============================================================================

#include "creatures/players/bot/bot_engine_impl.hpp"

// ============================================================================
// PZ-blocked roaming (Feature 2) — per-bot mill-around timer.
// ============================================================================





// ============================================================================
// Waypoint type parser
// ============================================================================



// Walk-on FC/teleport: tile has FLOORCHANGE or TELEPORT flag — server handles z-transition.
// FLOORCHANGE: stairs, open holes/trapdoors (queryDestination handles)
// TELEPORT: ventilation grilles, slime slides, magic forcefields (action scripts handle)






// ============================================================================
// Player-proximity weighting helpers (2026-06-15)
// Bias hibernated bots' next task/location toward real-player / cast-watched-bot
// anchors (currentAnchorPts_) so the virtual simulator funnels ambient traffic
// toward players. Distances are z-agnostic Chebyshev (matches hibernation/density).
// ============================================================================

// Min Chebyshev distance from p to the nearest anchor. -1 when there are no anchors
// (callers take the uniform fast path before calling, but -1 is handled defensively).
int32_t BotEngine::minChebToAnchor(const Position& p) const {
	int32_t best = -1;
	for (const auto& a : currentAnchorPts_) {
		const int32_t d = std::max(std::abs(static_cast<int32_t>(p.x) - static_cast<int32_t>(a.x)),
		                           std::abs(static_cast<int32_t>(p.y) - static_cast<int32_t>(a.y)));
		if (best < 0 || d < best) best = d;
	}
	return best;
}

// Tiered additive weight bonus for a candidate whose nearest anchor is minCheb tiles away.
int32_t BotEngine::proximityBonus(int32_t minCheb) const {
	if (minCheb < 0) return 0;                                  // no anchors
	if (minCheb <= livenessCfg_.proxNearTiles) return livenessCfg_.proxBonusNear;
	if (minCheb <= livenessCfg_.proxMidTiles)  return livenessCfg_.proxBonusMid;
	return 0;
}

// Min anchor distance over a capped, strided sample of a hunt's patrol waypoints
// (always includes first + last). Returns -1 if no patrol waypoints or no anchors.
// #303: measured to the anchors that may attract `guid` (proxBiasCheb: real players always, a cast
// camera only within its budget); camOut = the nearest one's camera id (0 = a real player).
int32_t BotEngine::sampledMinChebForScript(const HuntScript& s, uint32_t guid, uint32_t* camOut) const {
	if (camOut) *camOut = 0;
	const auto& wps = s.patrolWaypoints;
	const size_t n = wps.size();
	if (n == 0) return -1;
	const size_t cap = static_cast<size_t>(std::max(2, livenessCfg_.proxSampleCap));  // >=2 → stride safe
	const size_t stride = (n <= cap) ? 1 : (n - 1) / (cap - 1);
	int32_t best = -1;
	uint32_t bestCam = 0;
	auto take = [&](const Position& p) {
		uint32_t cam = 0;
		const int32_t d = proxBiasCheb(currentAnchorPts_, p, guid, &cam);
		if (d >= 0 && (best < 0 || d < best)) { best = d; bestCam = cam; }
	};
	for (size_t i = 0; i < n; i += stride) {
		take(wps[i].pos);
	}
	take(wps[n - 1].pos);                                       // always include last
	if (camOut) *camOut = bestCam;
	return best;
}

// Min anchor distance to a town's POI footprint (depot/temple/boat/NPCs); falls back
// to the town temple. Returns -1 when there are no anchors.
// #303: same anchor filter and camOut as sampledMinChebForScript.
int32_t BotEngine::minChebToTown(uint32_t townId, uint32_t guid, uint32_t* camOut) {
	if (camOut) *camOut = 0;
	if (currentAnchorPts_.empty()) return -1;
	int32_t best = -1;
	uint32_t bestCam = 0;
	auto& allPOIs = getCityPOIs();
	auto it = allPOIs.find(townId);
	if (it != allPOIs.end()) {
		for (const auto& poi : it->second) {
			uint32_t cam = 0;
			const int32_t d = proxBiasCheb(currentAnchorPts_, poi.pos, guid, &cam);
			if (d >= 0 && (best < 0 || d < best)) { best = d; bestCam = cam; }
		}
	}
	if (best < 0) {
		if (auto town = g_game().map.towns.getTown(townId)) {
			best = proxBiasCheb(currentAnchorPts_, town->getTemplePosition(), guid, &bestCam);
		}
	}
	if (camOut) *camOut = bestCam;
	return best;
}

// Weighted index pick in [0,n). Valid index for n>=1; all-zero weights degrade to
// uniform; total capped at INT32_MAX for uniform_random(int,int).
size_t BotEngine::weightedPick(const std::vector<int32_t>& w) {
	const size_t n = w.size();
	if (n == 0) return 0;                                       // defensive; callers guard n>=1
	int64_t total = 0;
	for (int32_t x : w) total += (x > 0 ? x : 0);
	if (total <= 0) return static_cast<size_t>(uniform_random(0, static_cast<int32_t>(n) - 1));
	// overflow guard; cap<total is dead in practice (max total « INT32_MAX)
	const int32_t cap = static_cast<int32_t>(std::min<int64_t>(total, INT32_MAX));
	const int32_t roll = uniform_random(1, cap);
	int64_t cum = 0;
	for (size_t i = 0; i < n; ++i) {
		cum += (w[i] > 0 ? w[i] : 0);
		if (roll <= cum) return i;
	}
	return n - 1;                                               // rounding tail
}

// Tally a weighted selection by the chosen candidate's anchor distance tier, and emit a
// rate-limited per-selection [PROXBIAS] line (1/sec) so we can confirm the bias is firing.
void BotEngine::recordProxSelection(int32_t chosenDist, const char* kind, uint32_t guid, const std::string& pick) {
	if (chosenDist < 0 || chosenDist > livenessCfg_.proxMidTiles) s_proxSelFar++;
	else if (chosenDist <= livenessCfg_.proxNearTiles) s_proxSelNear++;
	else s_proxSelMid++;
	const int64_t now = OTSYS_TIME();
	if (now - s_lastProxBiasLogMs >= 1000) {
		s_lastProxBiasLogMs = now;
		botlog::debug("[PROXBIAS] kind={} guid={} pick='{}' minCheb={} anchors={}",
			kind, guid, pick, chosenDist, currentAnchorPts_.size());
	}
}

// Resolves a percent-of-botPlayersOnline config key to a whole-bot limit
// (truncated, per design: 2.5% of 500 = 12.5 -> 12). The +1e-3 epsilon guards
// float32 key storage rounding the pct DOWN (e.g. 0.7f = 0.69999998..., so
// 0.7% of 1000 would floor to 6 instead of 7); it is far too small to promote
// a genuinely fractional product.

bool BotEngine::shouldGateWake(uint32_t guid) {
	// Single-shot force exemption for explicit wakes (cast-viewer login, partyhunt
	// support assembly, /cavebot wake). Consumed unconditionally — even on guid
	// mismatch — so a set flag can never outlive one gate decision and leak the
	// bypass to an unrelated proximity wake. See s_forceWakeGuid declaration.
	const bool forceWake = (s_forceWakeGuid != 0 && s_forceWakeGuid == guid);
	// BOT_AMBIENT_ROAM: read BOTH single-shot flags and reset BOTH before either early return.
	// Consuming the roam flag after the forceWake return would let a forced wake carry a stranded
	// roam flag past this decision and into an unrelated one — and the Lua proximity loop fires up
	// to five wakes every 300ms, so "unrelated" arrives almost immediately.
	const bool roamWake = (s_roamWakeGuid != 0 && s_roamWakeGuid == guid);
	// #80 round 13: an assist wake whose call still has density reserve (botGuildAssistDensityReserve).
	// Same single-shot discipline. It never skips a check: a ring or band that would refuse it lets it
	// through instead and says so in s_assistDensityOver; the slot is still counted below.
	const bool assistReserve = (s_assistReserveGuid != 0 && s_assistReserveGuid == guid);
	s_forceWakeGuid = 0;
	s_roamWakeGuid = 0;
	s_assistReserveGuid = 0;
	if (forceWake) return false;

	// Cascade exemption: party-leader cascade wakes never count against the cap. The
	// cap shapes WHICH party wakes (via the leader's gate decision); never which
	// members. Otherwise a party of 5 hitting an inner cap of 3 would split — leader
	// + 2 members wake, members 3-4 stay hibernated, and Party::create runs on a
	// partial roster. See Sonnet review in PERF_INVESTIGATION_2026-05-24.md.
	if (s_inPartyCascade) return false;  // false = "do not gate" (mirror of the boolean inversion below)

	// PARTY_HUNT exemption (2026-06-14): never density-gate a party member's wake. With the
	// hibernateBot lifecycle coupling, members normally only wake via the leader cascade
	// (already exempt above), so this is defense-in-depth for the residual independent paths:
	// admin mass-wake (wakeAllHibernatedBots), a member left hibernated at reload, or any
	// future per-member wake. Members must wake WITH their party, not be split by a dense
	// inner ring around the EK (which is exactly what blocked re-wakes in the oscillation bug).
	{
		auto pit = guidToIndex_.find(guid);
		if (pit != guidToIndex_.end() && bots_[pit->second].partyHuntId > 0) return false;
	}

	// Master flag: if disabled, all wakes go through. Telemetry still fires elsewhere
	// (refreshAnchorsIfStale runs unconditionally so [DENSITY] periodic logs continue).
	if (!g_configManager().getBoolean(BOT_DENSITY_CAP_ENABLED)) return false;

	auto it = guidToIndex_.find(guid);
	if (it == guidToIndex_.end()) return false;  // invalid guid, let wakeBot handle
	BotState& bot = bots_[it->second];

	// Set LRU timestamp unconditionally — every wake attempt (grant or skip) rotates
	// this bot to the back of the LRU queue so cap-locked dead zones can't form.
	const int64_t now = OTSYS_TIME();
	bot.lastWakeAttemptMs = now;

	if (currentAnchors_.empty()) return false;  // no anchors → no cap to enforce

	// BOT_LIVENESS_PACK Phase A.4 (refined Fix #12): AdvStone island density cap.
	// Only chest (mode 1) and training-dummy (mode 2) bots are EXEMPT — they
	// legitimately cluster on the same tiles and shouldn't get capped. Other
	// island bots (idling at waypoints, dwelling) go through the cap normally.
	// Density count in refreshAnchorsIfStale also EXCLUDES chest/dummy bots so
	// they don't crowd out the legitimate cluster.
	if (isOnAdvStoneIsland(bot.currentPos)
	    && (bot.advStoneDwellMode == 1 || bot.advStoneDwellMode == 2)) {
		return false;
	}

	const int32_t innerRadius = static_cast<int32_t>(g_configManager().getNumber(BOT_DENSITY_CAP_INNER_RADIUS));
	const int32_t midRadius   = static_cast<int32_t>(g_configManager().getNumber(BOT_DENSITY_CAP_MID_RADIUS));
	const int32_t outerRadius = static_cast<int32_t>(g_configManager().getNumber(BOT_DENSITY_CAP_OUTER_RADIUS));
	// hour-scaled while the time-of-day curve is on (s_roamCurve), else exactly pctOfBotTotal.
	const uint32_t innerLimit = botDensityLimitNow(0, BOT_DENSITY_CAP_INNER_LIMIT_PCT);
	const uint32_t midLimit   = botDensityLimitNow(1, BOT_DENSITY_CAP_MID_LIMIT_PCT);
	const uint32_t outerLimit = botDensityLimitNow(2, BOT_DENSITY_CAP_OUTER_LIMIT_PCT);

	// outerLimitPct=0 → hard no-wake zone beyond midRadius of EVERY anchor: liveness
	// concentrates within midRadius of where players actually are. Measured against
	// RAW anchor positions, not cluster centroids — per-cluster band checks dead-zone
	// bots adjacent to a second player 51-100 tiles away, and merged-cluster centroid
	// displacement both over- and under-gates (2026-06-12 review blocker). This check
	// is also independent of outerRadius containment, closing the "bot >outerRadius
	// from every centroid wakes ungated" hole. Inner/mid caps below stay centroid-
	// based and unchanged; their cumulative outer check is disabled at outerLimit==0
	// (counts[2] >= 0 is always true and would gate every wake — liveness blackout).
	// Known approximation (accepted): in an elongated merged cluster a bot can be
	// within midRadius of an EDGE anchor but outside midRadius of the centroid — the
	// band rule passes it and the centroid-based mid cap can't see it, so the
	// effective per-area awake ceiling is soft in multi-anchor chains. Dominant
	// single-player case is exact (centroid == player).
	// Band mode keys on the RAW configured pct, not the truncated outerLimit —
	// a nonzero pct that floors to 0 bots at small botPlayersOnline (3.0% below
	// ~34 total) must NOT silently enable the hard band; it just disables the
	// cumulative outer check below (the outerLimit > 0 guard).
	const bool hardBand = g_configManager().getFloat(BOT_DENSITY_CAP_OUTER_LIMIT_PCT) <= 0.0f;
	if (hardBand) {
		int32_t minAnchorCheb = INT32_MAX;
		for (const auto& ap : currentAnchorPts_) {
			const int32_t adx = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(ap.x));
			const int32_t ady = std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(ap.y));
			minAnchorCheb = std::min(minAnchorCheb, std::max(adx, ady));
		}
		if (minAnchorCheb > midRadius && assistReserve) {
			s_assistDensityOver = true; // #80: the band would refuse it; the assist reserve pays
		} else if (minAnchorCheb > midRadius) {
			// Rate-limited 60s per 50-tile area of the BOT (steady-state condition,
			// not an anomaly — the proximity loop retries band bots forever). High
			// bit distinguishes band keys from centroid cap_hit keys in the shared map.
			constexpr int32_t LOG_KEY_QUANT = 50;
			const uint64_t key = (1ULL << 63)
				| (static_cast<uint64_t>(bot.currentPos.x / LOG_KEY_QUANT) << 32)
				| (static_cast<uint64_t>(bot.currentPos.y / LOG_KEY_QUANT) << 8)
				| static_cast<uint64_t>(bot.currentPos.z);
			int64_t& lastLog = s_lastDensityCapHitLogMs[key];
			if (now - lastLog > 60000) {
				lastLog = now;
				botlog::debug("[DENSITY] band_gate guid={} bot_pos=({},{},{}) minAnchorCheb={} midRadius={} (outerLimitPct=0 no-wake band)",
					guid, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
					minAnchorCheb, midRadius);
			}
			return true;  // gate this wake
		}
	}

	// Pre-flight pass: check whether ANY cluster the bot falls into is at-or-above cap
	// in ANY ring it's in. If so, gate. Innermost-first so the [DENSITY] log shows the
	// tightest binding constraint.
	for (auto& cluster : currentAnchors_) {
		const int32_t dx = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(cluster.centroid.x));
		const int32_t dy = std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(cluster.centroid.y));
		const int32_t cheb = std::max(dx, dy);
		if (cheb > outerRadius) continue;  // bot not in this cluster's outer ring

		// BOT_AMBIENT_ROAM: roamers get botRoamReserveSlots EXTRA slots per ring that only they
		// may use, so an ambient bot never competes with an ordinary proximity wake.
		//
		//   organic: (counts - roamCounts) >= limit          -> gate
		//   roam:    roamCounts >= reserve                   -> gate  (reserve is full)
		//            OR counts >= limit + reserve            -> gate  (ring is at its true ceiling)
		//
		// The SUBTRACTION on the organic arm is what makes the reserve an addition rather than a
		// redistribution: without it three roamers standing inside the inner ring would push
		// counts to the base limit and start gating the very organic wakes the reserve was
		// supposed to leave untouched. Attribution is by cluster centroid for both arrays and both
		// arms — mixing that with nearest-anchor geometry would index one array under two
		// different partitions.
		const uint32_t reserve = roamWake
			? static_cast<uint32_t>(std::max<int64_t>(0, botRoamReserveSlotsNow()))
			: 0u;
		auto organic = [&](int ring) -> uint32_t {
			// Clamped: an underflow here would wrap to ~4 billion and silently disable the cap.
			return cluster.counts[ring] > cluster.roamCounts[ring]
				? cluster.counts[ring] - cluster.roamCounts[ring] : 0u;
		};
		auto gateRing = [&](int ring, uint32_t limit) -> bool {
			if (!roamWake) return organic(ring) >= limit;
			return cluster.roamCounts[ring] >= reserve || cluster.counts[ring] >= limit + reserve;
		};

		const char* gatedRing = nullptr;
		uint32_t gatedCount = 0, gatedLimit = 0;
		if (cheb <= innerRadius && gateRing(0, innerLimit)) {
			gatedRing = "inner"; gatedCount = cluster.counts[0]; gatedLimit = innerLimit + reserve;
		} else if (cheb <= midRadius && gateRing(1, midLimit)) {
			gatedRing = "mid"; gatedCount = cluster.counts[1]; gatedLimit = midLimit + reserve;
		} else if (outerLimit > 0 && gateRing(2, outerLimit)) {  // bot is in outer by construction
			gatedRing = "outer"; gatedCount = cluster.counts[2]; gatedLimit = outerLimit + reserve;
		}

		if (gatedRing && assistReserve) {
			s_assistDensityOver = true; // #80: over the cap; the assist reserve pays (logged by the caller)
			continue;
		}
		if (gatedRing) {
			// Per-cluster 5s rate-limit on cap_hit log. Phase B.1 fix (2026-06-01):
			// quantize centroid to 50-tile buckets (= botDensityAnchorClusterRadius)
			// so anchor drift doesn't reset the rate-limit slot. Pre-fix observed
			// 482 distinct exact centroids over 6h (one anchor walking through a
			// city drifted across 62 distinct centroids in one logical cluster),
			// effectively defeating the 5s limit and producing 342 sub-5s log
			// violations. Quantization collapses that to ~37 logical slots — one
			// per visited city area — preserving meaningful per-area diagnostics.
			constexpr int32_t LOG_KEY_QUANT = 50;
			const uint64_t key = (static_cast<uint64_t>(cluster.centroid.x / LOG_KEY_QUANT) << 32)
				| (static_cast<uint64_t>(cluster.centroid.y / LOG_KEY_QUANT) << 8)
				| static_cast<uint64_t>(cluster.centroid.z);
			int64_t& lastLog = s_lastDensityCapHitLogMs[key];
			if (now - lastLog > 5000) {
				lastLog = now;
				botlog::debug("[DENSITY] cap_hit guid={} roam={} bot_pos=({},{},{}) cluster=({},{},{}) ring={} count={} cap={} counts=[{},{},{}] roamCounts=[{},{},{}]",
					guid, roamWake ? "yes" : "no",
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
					cluster.centroid.x, cluster.centroid.y, cluster.centroid.z,
					gatedRing, gatedCount, gatedLimit,
					cluster.counts[0], cluster.counts[1], cluster.counts[2],
					cluster.roamCounts[0], cluster.roamCounts[1], cluster.roamCounts[2]);
			}
			return true;  // gate this wake
		}
	}

	// All cluster checks passed. Reserve the slot: increment counters for every cluster
	// ring this bot falls into. Done BEFORE wakeBot returns so back-to-back wakes in the
	// same dispatcher event see the updated counters.
	for (auto& cluster : currentAnchors_) {
		const int32_t dx = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(cluster.centroid.x));
		const int32_t dy = std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(cluster.centroid.y));
		const int32_t cheb = std::max(dx, dy);
		if (cheb > outerRadius) continue;
		cluster.counts[2]++;
		// A roam grant reserves in BOTH arrays, mirroring how refreshAnchorsIfStale counts a
		// ledgered bot. Reserving only in counts would leave the reserve looking free until the
		// next anchor refresh and let a burst overshoot the ceiling.
		if (roamWake) cluster.roamCounts[2]++;
		if (cluster.counts[2] > cluster.peakCounts[2]) cluster.peakCounts[2] = cluster.counts[2];
		if (cheb <= midRadius) {
			cluster.counts[1]++;
			if (roamWake) cluster.roamCounts[1]++;
			if (cluster.counts[1] > cluster.peakCounts[1]) cluster.peakCounts[1] = cluster.counts[1];
		}
		if (cheb <= innerRadius) {
			cluster.counts[0]++;
			if (roamWake) cluster.roamCounts[0]++;
			if (cluster.counts[0] > cluster.peakCounts[0]) cluster.peakCounts[0] = cluster.counts[0];
		}
	}
	return false;  // do not gate
}

uint32_t BotEngine::wakeBotsInRadius(const Position& pos, int radius) {
	// Pre-wake hook from Game::internalTeleport. Snapshot guids first to avoid iterator
	// invalidation if wakeBot's party-leader cascade mutates bots_/hibernationPool_.
	// beginWakeBurst clears the per-burst tile reservations so chooseWakePosition can
	// spread bots that share the same virtualPos to adjacent free tiles.

	// #255: test-scope switch. A GM's /goto or /town is the burst that filled the Thais hub in
	// #238/#171/#166; with wake proximity off it wakes nobody. Count the bots it would have offered.
	if (!s_wakeProximityOn) [[unlikely]] {
		uint32_t would = 0;
		for (const auto& bot : bots_) {
			if (!bot.hibernated) continue;
			if (s_wakeZRuleOn && !wakeZReachable(pos, bot.currentPos)) continue; // #260
			const int32_t dx = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(pos.x));
			const int32_t dy = std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(pos.y));
			if (dx <= radius && dy <= radius) would++;
		}
		s_wakeProx60s.burst += would;
		s_wakeProx60s.burstEvents++;
		botlog::debug("[WAKEPROX] burst suppressed at ({},{},{}) radius={} candidates={}",
			pos.x, pos.y, pos.z, radius, would);
		return 0;
	}
	beginWakeBurst();

	// Phase B.1 fix (2026-06-01): FORCE-INVALIDATE the anchor cache before refreshing.
	// This call always represents a positional discontinuity (player just teleported via
	// boat NPC, scroll, ladder, death-to-temple, /goto, etc.). A 50ms stale-cache check
	// is wrong here: if BotEngine::tick refreshed <50ms before the teleport, the cluster
	// is cached at the OLD player position. The new candidates at the destination fall
	// outside the old cluster's outer ring → shouldGateWake's "no matching cluster" branch
	// returns "do not gate" for every candidate → cap fully bypassed for the burst.
	// Verified at 14:45:29: 37 wakes at Ab'Dendriel with zero cap_hit logs, while
	// cluster_dissolve fired 0.2s later for the Thais centroid 350 tiles away — proving
	// the cache was holding the pre-teleport cluster during the burst. The explicit
	// `anchorsRefreshedAt_ = 0` is belt-and-braces (refreshAnchorsIfStale(0) alone is
	// sufficient since `(now - 0) < 0` is always false), but makes the cache-poisoning
	// intent obvious at the call site.
	anchorsRefreshedAt_ = 0;
	refreshAnchorsIfStale(0);

	std::vector<uint32_t> guids;
	guids.reserve(16);
	uint32_t zSkipped = 0;
	for (const auto &bot : bots_) {
		if (!bot.hibernated) continue;
		// Chebyshev ring (matches bot_hibernation.lua's wake ring), then #260's floor rule.
		const int32_t dx = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(pos.x));
		const int32_t dy = std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(pos.y));
		if (dx <= radius && dy <= radius) {
			if (!wakeZReachable(pos, bot.currentPos)) {
				zSkipped++;
				if (s_wakeZRuleOn) continue;   // off = the A/B "before" arm: counted, still woken
			}
			guids.push_back(bot.guid);
		}
	}
	s_wakeZBurstCand += guids.size() + (s_wakeZRuleOn ? zSkipped : 0);
	if (s_wakeZRuleOn) s_wakeZBurstSkipped += zSkipped;
	botlog::debug("[WAKEZ] burst at=({},{},{}) radius={} rule={} cand={} zskip={}", pos.x, pos.y, pos.z, radius,
		s_wakeZRuleOn ? "on" : "off", guids.size() + (s_wakeZRuleOn ? zSkipped : 0), zSkipped);

	// Phase B: LRU sort — wake the bot with the OLDEST lastWakeAttemptMs first so a
	// repeated wake burst at the same anchor rotates through all candidates instead of
	// always picking the same ones (cap-locked dead zones).
	std::sort(guids.begin(), guids.end(), [this](uint32_t a, uint32_t b) {
		const auto itA = guidToIndex_.find(a);
		const auto itB = guidToIndex_.find(b);
		if (itA == guidToIndex_.end() || itB == guidToIndex_.end()) return false;
		return bots_[itA->second].lastWakeAttemptMs < bots_[itB->second].lastWakeAttemptMs;
	});
	// JITTER DIAGNOSTIC: reset burst accumulators, set callsite, log totals at exit.
	int64_t jitter_burstStart = botMonoMs(); // JITTER FIX: real clock (cached read froze wall= at 0)
	s_wakeBurstAccumMs = 0;
	s_wakeBurstMaxSingleMs = 0;
	s_wakeBurstCount = 0;
	s_wakeBurstCallSite = "teleport";  // wakeBotsInRadius is only called from internalTeleport
	// Publish the arrival point so wakeBot can give the bots the player can actually SEE a short
	// quiet window instead of the full anti-cascade stagger. Scoped to this loop and cleared at exit,
	// mirroring s_wakeBurstCallSite: single-wake paths (the 300ms Lua monitor, /cavebot wake, cast
	// login) must keep their existing behaviour rather than read a stale centre.
	s_burstCenter = pos;
	s_burstCenterValid = true;
	uint32_t count = 0;
	for (uint32_t guid : guids) {
		// TELEPORT burst: a real player just teleported in and gets a full map redraw,
		// so "pop-in" is expected — skip off-screen relocation + login sparkle, and keep
		// the full GUID quiet stagger (anti-cascade for up-to-100-tile-radius mass wakes).
		s_proximityWake = false;
		if (wakeBot(guid)) ++count;
	}
	int64_t jitter_burstWall = botMonoMs() - jitter_burstStart;
	if (s_wakeBurstAccumMs > 20 || jitter_burstWall > 20) {
		botlog::slow(jitter_burstWall, "[WAKE_BURST] count={} total={}ms wall={}ms maxSingle={}ms callSite={}",
			s_wakeBurstCount, s_wakeBurstAccumMs, jitter_burstWall,
			s_wakeBurstMaxSingleMs, s_wakeBurstCallSite);
	}
	s_wakeBurstCallSite = "proximity";  // reset for future single-wake paths
	s_burstCenterValid = false;         // stale centre must never leak into single-wake paths
	botPerf_.wakesTeleport += count; // PERF HARNESS: burst wakes, separated from proximity wakes
	return count;
}

void BotEngine::logHuntAssign(const BotState& bot, uint32_t scriptId, const char* tag) const {
	// Find the script. ~200 entries, linear scan is fine — fires at ~0.1/sec server-wide.
	const HuntScript* script = nullptr;
	for (const auto& s : huntScripts_) {
		if (s.id == scriptId) { script = &s; break; }
	}
	if (!script) return;
	// Use first patrol waypoint as the "spawn coords" — user can /teleport there to watch.
	Position spawnPos = script->patrolWaypoints.empty() ? Position() : script->patrolWaypoints[0].pos;
	std::string townName;
	if (auto town = g_game().map.towns.getTown(script->townId); town) {
		townName = town->getName();
	} else {
		townName = std::to_string(script->townId);
	}
	// `tag` (#228): a recovery route borrows the nearest script's waypoints as a walk home whatever the
	// bot's level -- say so, or a lv1143 bot "assigned" a lv8-100 hunt reads as a selection bug.
	botlog::debug("[HuntAssign] {} (lv{} voc{}) -> '{}' (id={} town={}) spawn=({},{},{}){}{}",
		bot.name, bot.cachedLevel, static_cast<int>(bot.vocationId),
		script->name, scriptId, townName,
		spawnPos.x, spawnPos.y, spawnPos.z, tag ? " " : "", tag ? tag : "");
}

bool BotEngine::recoverOrphanForReload(uint32_t guid, const std::shared_ptr<Player>& player) {
	// Reload-recovery for hibernated bots whose Player object survived the dlclose
	// (because Lua's BotPlayers table holds a strong shared_ptr) but whose BotState
	// + hibernationPool entry were destroyed with the old engine.
	//
	// Bring the Player back to a clean "in-world, not active, not hibernated" state
	// so that the standard reactivateBotForReload teleport-to-POI flow can run on it
	// uniformly. After this returns true, the caller (Lua executeReload) treats the
	// bot like any other newly-registered bot.
	//
	// Skip if a BotState for this guid already exists — botReregisterAll may have
	// covered this bot if it was awake (not hibernated) at reload time.
	if (guidToIndex_.find(guid) != guidToIndex_.end()) {
		return true; // already registered, nothing to do
	}
	if (!player) {
		botlog::debug("[BotEngine] recoverOrphanForReload: null player for guid={}", guid);
		return false;
	}

	// Restore the Player to "live creature" state — these flags were set during
	// hibernate's removeCreature path and need clearing before re-attach to g_game.
	player->setNotRemoved();
	player->clearTileParent();

	// Re-add to g_game()'s player map so getPlayerByName/getPlayers find it again.
	g_game().addPlayer(player);
	player->setOnline(true);

	// Silently place at the bot_manager.lua staging tile. No spectators there →
	// no packet emission, no onCreatureAppear hook fires. The Player is now in
	// the world but invisible to clients.
	const Position stagingPos(31970, 32283, 7);
	if (!g_game().internalPlaceCreature(player, stagingPos, false, true)) {
		botlog::debug("[BotEngine] recoverOrphanForReload: failed to place '{}' at staging tile",
			player->getName());
		// Roll back addPlayer to keep g_game().players_ consistent
		g_game().removePlayer(player);
		player->setOnline(false);
		return false;
	}

	// Create a fresh BotState in the new engine. registerBot initializes
	// active=false, hibernated=false (line 1953) — the standard "newly registered,
	// awaiting activation" state. Lua's reactivateBotForReload loop will then
	// teleport the bot to depot/boat/temple/PZ via the random distribution.
	registerBot(player);

	botlog::debug("[BotEngine] recoverOrphanForReload: '{}' (guid={}) re-attached at staging, awaiting reactivation",
		player->getName(), guid);
	return true;
}


// ============================================================================
// Adventurer's Stone trip (POIType::ADVENTURER_STONE) — shared constants
//
// MOVED to the top of bot_engine.cpp (Phase 4) so the v2 virtual simulator's
// `virtualAdvanceIdle` can reach `findAdventurerStoneTownAt` and `kAdventurerStoneDest`.
// Anonymous-namespace symbols are only visible after their definition in the
// translation unit, so this block must precede any caller.
//
// Mimics data-otservbr-global/scripts/actions/adventurers_guild/adventurers_stone.lua:
//   1. Bot at any temple PZ uses item 16277 → teleported to (32210, 32300, 6)
//   2. Bot tours the dungeon following the route loaded in adventurerStoneRoute_
//   3. Dwells once at a random non-stairs node waypoint for 5-30 min
//   4. Steps onto magic forcefield at (32210, 32292, 6) → server-side aid:4253 MoveEvent
//      (data-otservbr-global/scripts/movements/teleport/adventurers_guild.lua) reads
//      the storage value set in step 1 and teleports the bot back to that town's temple.
//
// We mimic the Lua action handler directly in C++ (set storage + teleport) rather than
// invoke the engine's USE_WITH path, because the stone is a "use self" Action(:id) — not
// a "use with target" — and useItemEx() does not dispatch to onUse for self-target items.
// ============================================================================


// ============================================================================
// v2 Virtual Simulator (BOT_HIBERNATION_V2.md)
// ----------------------------------------------------------------------------
// Runs every ~30s for hibernated bots. Advances position + state-machine
// fields purely in C++ memory — no spells, mana, healing, combat, damage,
// death, loot, items, party formation, NPCs, tile interactions. Live AI
// resumes seamlessly from advanced state when bot is woken.
// ============================================================================


// Phase 6: index-based virtual progression. Advance the waypoint index by
// `elapsed_ms / VIRTUAL_MS_PER_WAYPOINT` and snap the bot's position to the
// resulting waypoint. Returns the new index, clamped to size (caller checks
// `newIdx >= size` for phase transition / route exhaustion).
//
// Replaces the prior distance-interpolation model. The simpler index-based
// model has two key advantages: (1) wake position is always exactly a script
// waypoint (always reachable, semantically meaningful) rather than a possibly-
// invalid interpolated mid-segment tile; (2) trip duration is predictable
// (waypoint_count × 5s) regardless of segment geometry — ideal for travel
// routes with mixed short/long segments (e.g., city walks + boat teleports).
size_t BotEngine::advanceWaypointIdx(uint32_t guid, size_t currentIdx, size_t totalSize, int64_t elapsed_ms) {
	// 2026-06-10 fix: was `steps = elapsed_ms / 5000` which integer-floored to 0 whenever
	// per-bot elapsed_ms < 5000ms (the observed steady state at ~100ms per visit), freezing
	// the index after the single first-visit step (5000ms fallback at virtualTick lastMs==0).
	// Now accumulates fractional progress in waypointLeftoverMs_[guid]; 50 consecutive 100ms
	// visits = 5000ms total = 1 wp advance, matching the designed 1 wp / 5s wall-clock speed.
	// Leftover persists across virtualTick visits AND across hunt-phase transitions; the
	// inter-phase bleed (up to 4999ms head-start) is cleared in virtualAdvanceHunting at the
	// HUNT:VT transition site so first-wp accuracy on a new phase is restored.
	if (totalSize == 0 || elapsed_ms <= 0) return currentIdx;
	int64_t &leftover = waypointLeftoverMs_[guid];
	int64_t total = leftover + elapsed_ms;
	size_t steps = static_cast<size_t>(total / VIRTUAL_MS_PER_WAYPOINT);
	leftover = total % VIRTUAL_MS_PER_WAYPOINT;
	if (steps == 0) return currentIdx;
	return std::min(currentIdx + steps, totalSize);
}

// Advance bot through bot.cityRouteWps by one virtual tick. Returns the status
// the caller needs to act on:
//   NotActive     — no route currently loaded; caller proceeds with its own logic
//   StillWalking  — index advanced, currentPos snapped to new waypoint, caller MUST return
//   JustCompleted — route exhausted this tick; cityRouteWps/Idx/followingCityRoute cleared.
//                   Caller MUST perform its own phase transition before returning.
BotEngine::VirtualRouteStatus BotEngine::virtualTickCityRoute(BotState &bot, int64_t elapsed_ms) {
	if (!bot.followingCityRoute || bot.cityRouteWps.empty()) {
		return VirtualRouteStatus::NotActive;
	}
	size_t newIdx = advanceWaypointIdx(bot.guid, bot.cityRouteIdx, bot.cityRouteWps.size(), elapsed_ms);
	wpRankVirtual(bot, "ROUTE", bot.cityRouteWps, bot.cityRouteIdx, newIdx); // #6: the twin's passes
	bot.cityRouteIdx = newIdx;
	// #296: where the twin "stands" at a waypoint. A USE_WITH is done from BESIDE its target (a shrine, a
	// lever, a door): parking the bot on the target tile put it, after a save and restart, bodily ON the
	// earth shrine (32973,32226,7), where it made every live crosser's gem miss (the use resolves to the top
	// creature). The waypoint before it is where the live walker stands to use it.
	auto restPos = [&](size_t i) -> Position {
		if (bot.cityRouteWps[i].type != WaypointType::USE_WITH) {
			return bot.cityRouteWps[i].pos;
		}
		return i > 0 ? bot.cityRouteWps[i - 1].pos : bot.currentPos;
	};
	if (newIdx < bot.cityRouteWps.size()) {
		bot.currentPos = restPos(newIdx);
		return VirtualRouteStatus::StillWalking;
	}
	// Route exhausted. #296: a long elapsed step can run past the last waypoints in one go; the walk still
	// ended where the route ends (it used to leave the bot where the step began: 0-s virtual crossings
	// "fell back" from the portal they had not yet taken).
	bot.currentPos = restPos(bot.cityRouteWps.size() - 1);
	// Clear state and let caller transition phase
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;
	return VirtualRouteStatus::JustCompleted;
}

void BotEngine::virtualTick(int64_t budget_ms) {
	// PERF_INVESTIGATION_2026-05-24 Phase A (2026-05-31): wall-clock-budgeted virtual
	// sim with rolling index across bots_. Replaces the prior 5s-gate + 4-bucket
	// round-robin (which burst-processed ~25% of hibernated bots every 5s, causing
	// 5s GAP_SLOW spikes confirmed in Phase B baseline). The caller computes budget_ms
	// from the tickBody EWMA: 3ms at low load, 1ms at moderate load, 0 (defer) at high
	// load. Self-throttling: virtual-sim work NEVER blocks the dispatcher.
	//
	// Rolling index s_virtualTickIndex walks bots_ forward across ticks. Bots are not
	// touched on a deterministic schedule (no bucket modulo), but per-bot
	// s_lastBotAdvanceMs ensures each bot's advance functions see the correct elapsed
	// time regardless of when they're processed.
	//
	// Worst-case staleness: bounded by sustained-load duration. Under normal load
	// (loadEwma < 30ms), full 3ms budget processes ~120 bots/tick = 750 hibernated
	// bots covered every 6 ticks (600ms) — far faster than the prior 20s cadence.
	// Under sustained high load, virtual sim defers indefinitely; bots' currentPos
	// goes stale but they're hibernated so nobody sees them. On wake,
	// chooseWakePosition validates the (possibly stale) virtualPos and falls back to
	// safe tiles. Wake latency itself is unaffected by this function.
	if (budget_ms <= 0 || bots_.empty()) return;

	// Per-bot last-advance tracking so each bot sees the correct elapsed time
	// regardless of which tick advances it. First-time fallback is 5000ms to match
	// the prior 5s-gate warm-up cadence (so cooldown counters aren't suddenly slammed
	// by a 100ms elapsed on freshly-warmed bots).
	// Moved from static local to instance member (lastVirtualAdvanceMs_) so hibernateBot
	// can reset on awake→hibernated transitions and avoid spurious VT_LAGs.
	static size_t s_virtualTickIndex = 0;
	static int64_t s_lastVtLagWarn = 0;
	static int64_t s_lastVtHeartbeat = 0;
	static uint64_t s_vtAdvancedSinceHeartbeat = 0;
	constexpr int64_t VT_LAG_WARN_MS = 60000;

	const int64_t now = OTSYS_TIME(); // cached epoch ms — per-bot elapsed bookkeeping (cycle granularity is fine)
	// JITTER FIX 2026-06-10: the wall-clock budget MUST use a real clock — with the
	// cached OTSYS_TIME the break below never fired and every call processed ALL
	// hibernated bots (the Phase-A budget was inert; confirmed live by VT_HEARTBEAT
	// arithmetic: 14,649 advances/s = 3 leaked loops x ALL 487 bots x 10Hz).
	const int64_t vt_start_mono = botMonoMs();

	size_t checked = 0;
	uint32_t advanced = 0;
	const size_t totalBots = bots_.size();

	while (checked < totalBots) {
		if (s_virtualTickIndex >= bots_.size()) {
			s_virtualTickIndex = 0;
		}
		BotState &bot = bots_[s_virtualTickIndex];
		s_virtualTickIndex++;
		checked++;

		if (!bot.hibernated) continue;

		int64_t &lastMs = lastVirtualAdvanceMs_[bot.guid];
		int64_t per_bot_elapsed = (lastMs == 0) ? 5000 : (now - lastMs);
		if (bot.resident && per_bot_elapsed < 1000) continue; // it only changes its place now and then

		// VT_LAG: warn when a bot's advance is stale beyond threshold. Rate-limited
		// globally so a sustained defer storm doesn't spam the log.
		// Position/town/state + route fields included to test the chronic-bot route/location
		// hypothesis. Cluster signals:
		//   - position clusters → location-specific (broken waypoint, unreachable next-step)
		//   - hunt id:phase:wp repeats → hunt-route bug at a specific step
		//   - travel='walk_to_boat'/'at_boat'/etc clusters → city-travel state machine stall
		//   - advStone phase repeats → AdvStone state machine stall
		//   - cityWp clusters → city-route waypoint walk stall
		// Empty/zero route fields signal "not applicable" for the bot's current state.
		if (lastMs != 0 && per_bot_elapsed > VT_LAG_WARN_MS && (now - s_lastVtLagWarn) > 60000) {
			s_lastVtLagWarn = now;
			botlog::debug("[VT_LAG] bot guid={} name='{}' pos=({},{},{}) town='{}' state={} hunt={}:{}:{} travel='{}' advStone={}:{}:{} cityWp={} elapsed={}ms (>{}ms threshold) — sustained load deferral",
				bot.guid, bot.name,
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
				bot.townName, static_cast<int>(bot.state),
				bot.huntScriptId, static_cast<int>(bot.huntPhase), bot.huntWaypointIdx,
				bot.travelPhase,
				bot.advStoneActive ? 1 : 0, bot.advStonePhase, bot.advStoneRouteIdx,
				bot.cityRouteIdx,
				per_bot_elapsed, VT_LAG_WARN_MS);
		}

		lastMs = now;
		if (bot.resident) {
			virtualTickResident(bot, now);
			continue;
		}

		// #384 twin: a bot hibernated during its post-death temple chill holds still until it ends.
		if (bot.deathPauseUntil > 0 && virtualDeathChillTick(bot, now)) continue;

		// #27: a bot asleep in a bed is frozen where it lies -- no virtual hunt, walk or travel.
		if (!bedSleepers_.empty() && bedSleepers_.count(bot.guid) > 0) continue;

		// #72 twin of the awake hold: a bot that answered a wts/wtb waits where it marked itself.
		if (tradeHoldsBot(bot.guid)) continue;

		// A house / shrine visit carried into hibernation (hibernateHouseVisit) ends here.
		if (!s_houseRuns.empty() || !s_shrineRuns.empty()) virtualTickVisitRuns(bot);

		// Seasonal events twin (bot_event.cpp): a hibernated bot on an event run travels / waits /
		// leaves on timers; legs in flight fall through to the TRAVELING / HUNTING twins below.
		if (!eventRuns_.empty() && virtualTickEventRun(bot)) continue;

		// Twin: a member of a boss raid that is asleep on its way there (a timer of raidTick).
		if (virtualTickRaid(bot)) continue;

		switch (bot.state) {
			case BotAIState::IDLE:
				virtualAdvanceIdle(bot, per_bot_elapsed);
				break;
			case BotAIState::DWELLING:
				virtualAdvanceDwelling(bot, per_bot_elapsed);
				break;
			case BotAIState::TRAVELING:
				virtualAdvanceTraveling(bot, per_bot_elapsed);
				break;
			case BotAIState::HUNTING:
				virtualAdvanceHunting(bot, per_bot_elapsed);
				break;
			case BotAIState::PARTY:
				virtualAdvancePartyHunt(bot, per_bot_elapsed);
				break;
			default:
				// COMBAT/PK_ATTACK/FLEEING shouldn't persist into hibernation; normalize to IDLE.
				// Twin of exitCombat. A kept attacker id made the bot look as if it were in a fight after it woke.
				if (bot.state == BotAIState::COMBAT || bot.state == BotAIState::FLEEING) {
					if (bot.state == BotAIState::FLEEING) {
						const int64_t now = OTSYS_TIME();
						botlog::debug("[FLEE_END] bot='{}' reason=asleep after={}s side=virtual pos=({},{},{})", bot.name,
							bot.fleeWatch.elapsed(now) / 1000, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
					}
					bot.attackerId = 0;
					bot.combatDecision.clear();
					bot.combatStartTime = 0;
					bot.lastCombatProgress = 0;
					bot.combatStalemateCount = 0;
					bot.hasPCPos = false;
					bot.hasFleeTarget = false;
					bot.fleeDirectional = false;
					bot.fleeWatch = {};
					bot.ignoredAttackerId = 0;
					bot.ignoredHitBack = false;
					bot.pvpManaSpent = 0;
					bot.followingCityRoute = false; // the flee's own route
					bot.cityRouteWps.clear();
					bot.cityRouteIdx = 0;
					bot.triedRouteSources.clear();
					bot.lastRouteDestination.clear();
					s_combatNoTargetSince.erase(bot.guid);
				}
				// #301: twin of exitCombat -- a fight that interrupted a journey resumes it.
				if (bot.state != BotAIState::PK_ATTACK && resumeJourneyAfterFight(bot, "virtual")) {
					break;
				}
				s_fightJourney.erase(bot.guid);
				// #386: twin of exitCombat / exitPK -- a fight that interrupted a hunt resumes the hunt.
				if (bot.huntScriptId > 0) {
					botlog::debug("[PK_EXIT] bot='{}' guid={} hunt={} phase={} from={} -> HUNTING side=virtual", bot.name,
						bot.guid, bot.huntScriptId, huntPhaseName(bot.huntPhase), botStateName(bot.state));
					bot.pkTarget = 0;
					bot.state = BotAIState::HUNTING;
					break;
				}
				bot.state = BotAIState::IDLE;
				bot.nextRerollTime = OTSYS_TIME() + 5000;
				break;
		}

		// Adventurer's Stone trip runs as an overlay on top of the base state machine
		if (bot.advStoneActive) {
			virtualAdvanceAdvStone(bot, per_bot_elapsed);
		}

		// Fix #11: hibernated bot channel chat (World Chat + Advertising only).
		// Bots not in the world (no spectators, no Local Chat) but still subscribed
		// to global channels. Gated by livenessCfg_.hibernatedChatEnabled. Cheap
		// per-bot: 2 timer checks + at most 2 talkToChannel attempts when timers fire.
		tickHibernatedChat(bot);

		++advanced;

		// Budget check every 4 advances: cheap inner loop with bounded overshoot.
		// One bot's advance is typically <100µs, so worst-case overshoot is <0.4ms.
		if ((advanced & 3) == 0) {
			if (botMonoMs() - vt_start_mono >= budget_ms) break;
		}
	}

	s_vtAdvancedSinceHeartbeat += advanced;

	// VT_HEARTBEAT: periodic summary, every 5 min. Confirms the rolling index is
	// progressing and reports per-period throughput for soak analysis.
	if (now - s_lastVtHeartbeat > 300000) {
		s_lastVtHeartbeat = now;
		botlog::debug("[VT_HEARTBEAT] advanced {} bots over 5min, index={}/{}, budget={}ms this call",
			s_vtAdvancedSinceHeartbeat, s_virtualTickIndex, bots_.size(), budget_ms);
		s_vtAdvancedSinceHeartbeat = 0;
	}
}

void BotEngine::virtualAdvanceIdle(BotState &bot, int64_t elapsed_ms) {
	// Adventurer's Stone overlay is the sole owner of the bot during a trip. Base IDLE
	// state machine (route walk, POI dwell, doActivityReroll) must not run — any of
	// those can mutate bot.currentPos and strand the bot away from its dwell target
	// on wake. Without this guard, a hibernated bot mid-Adv-Stone-trip can get
	// virtually relocated to e.g. Venore boat during phase-1 dwell; on cast reconnect,
	// the live AI's walk-to-target hits the 30s deadline and demotes to mode 0.
	// virtualAdvanceAdvStone (called by virtualTick after this) handles the full trip
	// lifecycle (route → dwell → forcefield → return) on its own.
	if (bot.advStoneActive) return;

	// #480: the live doIdle's idle-stuck net, for the virtual twin (same function, same exemptions).
	if (checkIdleStuck(bot)) return;

	// Per-tick city-route walking. Captured so POI/depot/nav handlers below can
	// distinguish "route just completed" (do arrival action) from "no route loaded
	// yet" (try to load one).
	auto routeStatus = virtualTickCityRoute(bot, elapsed_ms);
	if (routeStatus == VirtualRouteStatus::StillWalking) return;

	// POI walk: Phase D — walk city route to POI waypoint-by-waypoint when possible,
	// fall back to today's one-tick snap when no route exists. pendingNavDest holds
	// the destination route key ("depot"/"temple"/etc.) set alongside hasWalkTarget
	// at IDLE reroll (bot_engine.cpp:4160).
	if (bot.hasWalkTarget) {
		if (routeStatus == VirtualRouteStatus::NotActive) {
			// First entry: try loading the city route to the POI. If found, the next
			// virtualTick will walk it via virtualTickCityRoute.
			if (!bot.pendingNavDest.empty() && loadCityRouteCore(bot, "", bot.pendingNavDest)) {
				return;  // route loaded; subsequent ticks walk it
			}
			// No route loadable — fall through to arrival path (today's snap behavior).
		}
		// Either routeStatus == JustCompleted (route walked to end) or NotActive with
		// no loadable route. Snap exactly to walkTarget tile (route's last waypoint
		// may be close-but-not-exact for STAND-arrival semantics) and fire arrival logic.
		bot.currentPos = bot.walkTarget;
		bot.hasWalkTarget = false;
		bot.pendingNavDest.clear();

		// AdvStone intercept: mirror startAdventurerStoneTrip without engine ops.
		// The live AI (doIdle:4592) calls startAdventurerStoneTrip on POI arrival;
		// without this virtual mirror, hibernated bots dwell forever at the temple
		// instead of starting the dungeon trip. findAdventurerStoneTownAt is a pure
		// table lookup (no Player needed).
		if (bot.currentPOI && bot.currentPOI->type == POIType::ADVENTURER_STONE
				&& !adventurerStoneRoute_.empty()) {
			uint32_t townId = findAdventurerStoneTownAt(bot.currentPos);
			if (townId != 0) {
				bot.advStoneActive = true;
				bot.advStoneStartTownId = townId;
				bot.advStonePhase = 0;
				bot.advStoneRouteIdx = 0;
				bot.advStoneIdleAt = pickAdventurerStoneIdleIdx();
				bot.advStoneDwellUntil = 0;
				bot.advStoneDeadline = 0;
				armAdvStoneTripDeadline(bot.guid);
				// Pre-roll the 3-way sub-activity (waypoint / chest / dummy) here so a
				// player who later wakes this hibernated bot inherits a pre-picked mode
				// + target. selectAdvStoneSubActivity is Player-free (pure map queries:
				// collectAdjacentFree, collectFreeWithLOS). Live phase-1 walk-to-target
				// uses the rolled values on wake; virtual sim itself just dwells the
				// rolled-mode duration via advStoneDwellSecs(mode) when reaching idleAt.
				selectAdvStoneSubActivity(bot);
				bot.currentPOI = nullptr;
				bot.followingCityRoute = false;
				bot.cityRouteWps.clear();
				bot.cityRouteIdx = 0;

				// PRE-ADVANCE FIX (Sonnet-reviewed): skip the virtual route walk entirely.
				// Place the bot at its dwell endpoint (chest/dummy adjacent tile for mode
				// 1/2, idle waypoint for mode 0) from trip start onwards.
				//
				// Previously: bot.currentPos = kAdventurerStoneDest (WP 1 = entry tile),
				// virtualAdvanceAdvStone walks 1 wp/5s — taking ~85s to reach a typical
				// idleAt. Under sustained dispatcher load (observed VT_LAG of 60-992s,
				// virtualTick budget squeezed by per-tick body work), the bot never
				// advances past WP 1. A player teleporting to the island sees ALL bots
				// piled at WP 1 (entry tile), then they walk to their dwell positions
				// AFTER the player arrives — defeating the "alive island" UX.
				//
				// Pre-advance directly sets currentPos to the dwell endpoint, jumps
				// advStoneRouteIdx to idleAt, and starts phase-1 dwell. Wake-from-virtual
				// then lands at the right tile regardless of virtualSim catch-up.
				bot.advStoneRouteIdx = bot.advStoneIdleAt;
				bot.advStonePhase = 1;
				bot.advStoneDwellUntil = OTSYS_TIME() + advStoneDwellSecs(bot.advStoneDwellMode) * 1000LL;
				if (bot.advStoneDwellMode != 0 && bot.advStoneDwellTarget.x > 0) {
					// Mode 1 (chest) or mode 2 (dummy training) — adjacent walkable tile.
					bot.currentPos = bot.advStoneDwellTarget;
				} else if (bot.advStoneIdleAt > 0
						&& bot.advStoneIdleAt < adventurerStoneRoute_.size()) {
					// Mode 0 (random idle waypoint) — the picked NODE waypoint position.
					bot.currentPos = adventurerStoneRoute_[bot.advStoneIdleAt].pos;
				} else {
					// pickAdventurerStoneIdleIdx is documented to return a valid index;
					// hitting this means the route is malformed. Don't silently revert
					// to WP 1 — that re-introduces the exact bug this fix addresses.
					botlog::error("[BotEngine] virtual AdvStone trip-start: bot guid={} mode={} "
						"idleAt={} out of bounds (route size={}) — trip cancelled",
						bot.guid, static_cast<int>(bot.advStoneDwellMode),
						bot.advStoneIdleAt, adventurerStoneRoute_.size());
					bot.advStoneActive = false;
					return;
				}

				botlog::debug("[BotEngine] virtual AdvStone trip start (pre-advanced): "
					"bot guid={} town={} mode={} idleAt={} pos=({},{},{})",
					bot.guid, townId, static_cast<int>(bot.advStoneDwellMode),
					bot.advStoneIdleAt, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
				return; // state stays IDLE; virtualAdvanceAdvStone phase-1 dwells until expiry
			}
			// townId == 0 means the bot's current pos isn't in any known temple range.
			// Fall through to normal DWELLING — same as live behavior on PZ-check fail.
		}

		// Mirror live's POI-type branched dwell from doIdle (REROLL_POI_DWELL vs REROLL_NPC_DWELL).
		// Pre-fix this used uniform_random(15, 90) for all POIs, which meant hibernated bots
		// at depots/temples/boats spent only 15-90s per visit instead of the live 120-600s.
		bool isShortDwell = bot.currentPOI != nullptr
		    && (bot.currentPOI->type == POIType::NPC || bot.currentPOI->type == POIType::SHOP);
		int32_t dwellTime = isShortDwell
		    ? uniform_random(g_configManager().getNumber(BOT_DWELL_NPC_MIN_SEC), g_configManager().getNumber(BOT_DWELL_NPC_MAX_SEC))
		    : uniform_random(g_configManager().getNumber(BOT_DWELL_POI_MIN_SEC), g_configManager().getNumber(BOT_DWELL_POI_MAX_SEC));
		bot.dwellUntil = OTSYS_TIME() + dwellTime * 1000LL;
		bot.state = BotAIState::DWELLING;
		virtualMaybeSpar(bot); // #87 virtual twin: a depot dwell may be a simulated spar
		return;
	}

	// Phase E: depot locker walk. Set by travel arrival, POI arrival, or hunt prep
	// (hasDepotTarget + idleDepotTarget). Live AI walks via direct A* (no city route)
	// in doIdle (~line 5230). Virtual sim: load city route to "depot" POI first, then
	// snap exactly to the specific locker tile on arrival (route ends at depot POI,
	// which is ≈ but not exactly the locker). Mirrors live arrival timer to suppress
	// reroll for 20-60s like live (s_depotLockerRerollTime + bot.nextRerollTime).
	if (bot.hasDepotTarget && bot.idleDepotTarget.x > 0) {
		if (routeStatus == VirtualRouteStatus::NotActive) {
			if (loadCityRouteCore(bot, "", "depot")) {
				return;  // route loaded; subsequent ticks walk it
			}
			// No route — fall through to snap (matches today's behavior of stalling at
			// current position; live AI on wake will use direct A* to reach the locker).
		}
		bot.currentPos = bot.idleDepotTarget;
		bot.hasDepotTarget = false;
		int32_t waitSecs = uniform_random(20, 60);
		int64_t until = OTSYS_TIME() + waitSecs * 1000LL;
		s_depotLockerRerollTime[bot.guid] = until;
		bot.nextRerollTime = until;
		return;
	}

	// Reroll when idle and timer is due — doActivityReroll is null-Player-safe
	// (HUNT/CITYWALK branches early-return false on null player; TRAVEL branch is fully safe;
	// POI branch uses read-only g_game().map.getTile calls which are safe without a Player).
	if (OTSYS_TIME() >= bot.nextRerollTime) {
		doActivityReroll(bot);
	}
}

// Virtual twin of tickHouseVisit / tickShrineVisit for a visit hibernateHouseVisit carried over.
// The dwell itself is virtualAdvanceDwelling's pure dwellUntil timer (held at run.until + 5 s);
// this only ends the run on time, so its claims and the occupancy slot are handed back, and tears
// it down if anything moved the bot out of DWELLING (the live "interrupted"/"displaced" guards).
void BotEngine::virtualTickVisitRuns(BotState &bot) {
	const int64_t now = OTSYS_TIME();
	if (auto it = s_houseRuns.find(bot.guid); it != s_houseRuns.end()) {
		if (bot.state != BotAIState::DWELLING || it->second.phase != HousePhase::IDLE) {
			endHouseVisit(bot.guid, "virtual_interrupted");
		} else if (now >= it->second.until) {
			endHouseVisit(bot.guid, "dwell_end");
		}
		// endHouseVisit arms the door-aware planner for the LIVE walk out. The twin's walk is
		// index-based and ignores doors, and a planner entry on a hibernated bot would outlive it.
		if (!s_houseRuns.count(bot.guid)) s_houseExitPlanner.erase(bot.guid);
	}
	if (auto it = s_shrineRuns.find(bot.guid); it != s_shrineRuns.end()) {
		if (bot.state != BotAIState::DWELLING || it->second.phase != ShrinePhase::IDLE) {
			endShrineVisit(bot.guid, "virtual_interrupted");
		} else if (now >= it->second.until) {
			endShrineVisit(bot.guid, "dwell_end");
		}
	}
}

void BotEngine::virtualAdvanceDwelling(BotState &bot, int64_t /*elapsed_ms*/) {
	// Pure timer wait — no position change. checkVigilante / random PZ-tile selection skipped.
	if (OTSYS_TIME() >= bot.dwellUntil) {
		bot.state = BotAIState::IDLE;
		bot.nextRerollTime = OTSYS_TIME(); // fire reroll on next virtual tick
	}
}

// #368: a PREPARING / RESUPPLYING step the virtual machine has no branch for, inherited from the live
// doHuntPrepare at hibernation. The virtual machine moves only on a completed leg, an expired timer, or
// a leg load (which needs prepareWaitUntil == 0), so each of these sat until the doubled 10-min timeout:
//   step 2 + a timer  -- live step 2 (the shop walk) never sets one; before #368 the live 1 -> 2 left the
//                        expired depot dwell behind. Cleared, so the shop leg loads (as virtual 1 -> 2 does).
//   step 1, no timer  -- hibernated on the locker walk (live sets the dwell on arrival): the dwell it was
//                        walking to; with no locker target live goes straight to step 2, and so does this.
//   step 3, no timer  -- live reads it as an expired shop dwell (-> 4); the virtual skips 4, as on expiry.
//   step 4            -- the live-only conditional exit walk; the virtual 3 -> 5 skips it the same way.
// Every state the virtual machine creates itself (0 +/- timer, 1 + timer, 2 without, 3 + timer, 5) is left
// alone, so no designed dwell is shortened. Returns true when it changed something ([PREP_VT] line).
static bool virtualRepairInheritedPrepare(BotState& bot, const char* phase) {
	const int64_t now = OTSYS_TIME();
	const int step = bot.prepareStep;
	const int64_t waitLeftMs = bot.prepareWaitUntil > 0 ? bot.prepareWaitUntil - now : 0;
	const char* action = nullptr;
	if (step == 2 && bot.prepareWaitUntil > 0) {
		bot.prepareWaitUntil = 0;
		action = "clear_stale_wait";
	} else if (step == 1 && bot.prepareWaitUntil == 0) {
		if (bot.prepareHasTarget) {
			bot.prepareWaitUntil = now + uniform_random(30, 90) * 1000LL;
			action = "depot_dwell";
		} else {
			bot.prepareStep = 2;
			action = "to_shop";
		}
	} else if (step == 3 && bot.prepareWaitUntil == 0) {
		bot.prepareStep = 5;
		action = "shop_done";
	} else if (step == 4) {
		bot.prepareStep = 5;
		bot.prepareWaitUntil = 0;
		action = "exit_skipped";
	}
	if (!action) {
		return false;
	}
	botlog::debug("[PREP_VT] inherited guid={} name='{}' phase={} step={} waitLeftMs={} -> {} step={}", bot.guid,
		bot.name, phase, step, waitLeftMs, action, static_cast<int>(bot.prepareStep));
	return true;
}

// #121 telemetry for the virtual travel ceiling below. Read and written only in this TU, so a
// TU-local is correct here (nothing to share across engine TUs).
namespace {
	uint64_t s_vtravelTimeoutCount = 0;
	int64_t s_vtravelTimeoutLastLogMs = 0;
	// guid -> (the journey's s_travelStartTime, SIMULATED ms advanced in it). See the ceiling below.
	std::unordered_map<uint32_t, std::pair<int64_t, int64_t>> s_vtravelSimMs;
	constexpr int64_t VTRAVEL_MAX_STEP_MS = 5000; // one advance counts at most this much
}

void BotEngine::virtualAdvanceTraveling(BotState &bot, int64_t elapsed_ms) {
	// #427: twin of doTraveling's check, BEFORE the route walk: a journey hibernated beside its
	// destination's temple (a live bot respawned there, then hibernated) would otherwise walk its town's
	// boat route and "sail" to the town it is in.
	if (settleJourneyAtDestination(bot, "virtual", "tick")) {
		return;
	}
	// Per-tick city-route walking. Capture status so per-phase handlers can
	// distinguish "route just completed" (transition phase) from "no route loaded yet"
	// (try to load one).
	auto routeStatus = virtualTickCityRoute(bot, elapsed_ms);
	if (routeStatus == VirtualRouteStatus::StillWalking) return;

	// snapToward: bot "arrives" at a single-target position in one tick (5s).
	// Used as the no-route fallback for phases that don't yet support waypoint walking.
	auto snapToward = [&](const Position &target) {
		bot.currentPos = target;
		return true; // always "arrived" in one tick
	};

	// #121: the twin of doTraveling's global travel timeout. The live handler gives up after
	// 5 min (temple + IDLE); the virtual sim had no ceiling at all, so ANY phase that could not
	// complete held a hibernated bot in TRAVELING forever -- which is how Yalahar came to hold
	// 110 travelling bots (23-29 % of the population). The ceiling is 4x the live one because a
	// virtual leg walks at 1 waypoint / 5 s and a stitched multi-hop route can be long; it is a
	// backstop, not a pacing rule. On expiry the bot stays in the town it is in (no free trip
	// across the map), standing at that town's temple, IDLE -- the live outcome minus the
	// teleport home, which needs a Player the hibernated bot does not have.
	//
	// Review: the ceiling counts SIMULATED time, not wall clock. virtualTick defers the whole sim
	// under load (budget 0); counting wall clock, a long deferral would expire every travelling bot
	// at once when load clears, although none of them had advanced. Each advance adds its elapsed
	// time capped at VTRAVEL_MAX_STEP_MS (5 s, the first-visit fallback), so a deferred period adds
	// at most 5 s per bot, while in steady state (visits every ~0.1-0.6 s) simulated == wall time.
	{
		static constexpr int64_t VIRTUAL_TRAVEL_TIMEOUT_MS = 4 * 300000; // 20 min of simulated travel
		const int64_t now = OTSYS_TIME();
		if (!s_travelStartTime.contains(bot.guid)) {
			noteJourneyStateLost(bot, "virtual"); // #301
		}
		auto &travelStart = s_travelStartTime[bot.guid];
		if (travelStart == 0) travelStart = now;
		auto &sim = s_vtravelSimMs[bot.guid];
		if (sim.first != travelStart) sim = { travelStart, 0 }; // a new journey
		sim.second += std::clamp<int64_t>(elapsed_ms, 0, VTRAVEL_MAX_STEP_MS);
		if (sim.second > VIRTUAL_TRAVEL_TIMEOUT_MS) {
			s_vtravelTimeoutCount++;
			if (now - s_vtravelTimeoutLastLogMs >= 10000) {
				s_vtravelTimeoutLastLogMs = now;
				botlog::debug("[VTRAVEL_TIMEOUT] bot='{}' town={} phase='{}' dest={} pos=({},{},{}) after {}s simulated ({}s wall) -- virtual travel abandoned (total={})",
					bot.name, bot.townId, bot.travelPhase, bot.travelDestTownId,
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
					sim.second / 1000, (now - travelStart) / 1000, s_vtravelTimeoutCount);
			}
			noteTravelRestoreResult(bot, "timeout", "virtual"); // #270
			closeRoshamuulTrip(bot, "timeout", "virtual"); // #291
			if (auto c = s_shrineCross.find(bot.guid); c != s_shrineCross.end()) {
				botlog::debug("[SHRINE_CROSS] bot='{}' from={} to={} result=timeout side=virtual phase={} at=({},{},{})", bot.name,
					c->second.fromTown, c->second.toTown, bot.travelPhase, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
			}
			clearShrineTravel(bot.guid);
			s_vtravelSimMs.erase(bot.guid);
			s_travelStartTime.erase(bot.guid); s_travelDestPOI.erase(bot.guid); s_travelSrcPOI.erase(bot.guid);
			s_lastRouteEndPos.erase(bot.guid); s_travelArriveTarget.erase(bot.guid);
			s_routeProgress.erase(bot.guid); s_travelFcRecoveryCount.erase(bot.guid);
			// #240: a party leader travelling to its hunt (virtualTryStartPartyHunt) gives up the
			// party with the journey -- the live twin is doPartyHunt's leader_hunt_ended dissolve.
			if (bot.isPartyHuntLeader && bot.partyHuntId > 0) {
				dissolveVirtualPartyHunt(bot.partyHuntId, "virtual_travel_timeout");
			}
			if (bot.huntScriptId > 0) { // release the reservation, as the live timeout does
				// Review: only if THIS bot holds it -- another bot may own the script/group now.
				if (auto h = activeHunts_.find(bot.huntScriptId); h != activeHunts_.end() && h->second == bot.guid) {
					activeHunts_.erase(h);
				}
				for (const auto &s : huntScripts_) {
					if (s.id == bot.huntScriptId && !s.spawnGroup.empty()) {
						if (auto g = activeSpawnGroups_.find(s.spawnGroup); g != activeSpawnGroups_.end() && g->second == bot.guid) {
							activeSpawnGroups_.erase(g);
						}
						break;
					}
				}
				bot.huntScriptId = 0;
			}
			bot.pendingHuntAfterTravel = false;
			auto poiIt = cityPOIs_.find(bot.townId);
			if (poiIt != cityPOIs_.end()) {
				for (const auto &poi : poiIt->second) {
					if (poi.type == POIType::TEMPLE) { bot.currentPos = poi.pos; break; }
				}
			}
			bot.travelDestTownId = 0;
			bot.travelPhase.clear();
			bot.followingCityRoute = false;
			bot.cityRouteWps.clear();
			bot.cityRouteIdx = 0;
			bot.state = BotAIState::IDLE;
			bot.nextRerollTime = now + uniform_random(10, 30) * 1000LL;
			return;
		}
	}

	// #282: twin of the live shrine phases (bot_travel.cpp doShrineTravelPhase). Same routes, the same
	// crossing list (one waypoint per 5 s here), the same landing and town switch (finishShrineCrossing).
	if (bot.travelPhase == "walk_to_shrine") {
		const Position stand = bot.travelSrcBoatPos;
		if (routeStatus == VirtualRouteStatus::JustCompleted) {
			if (auto src = s_lastRouteSource.find(bot.guid); src != s_lastRouteSource.end() && !src->second.empty()) {
				bot.triedRouteSources.insert(src->second);
			}
		}
		const int32_t dist = std::max(std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(stand.x)),
			std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(stand.y)));
		if (stand.x == 0 || (dist <= 3 && bot.currentPos.z == stand.z)) {
			beginShrineCrossing(bot, "virtual");
			return;
		}
		// #291: the stand is reached by `*~carpet:` for Roshamuul's carpet, `*~shrine:` otherwise.
		const auto cross = s_shrineCross.find(bot.guid);
		if (loadCityRouteCore(bot, "", cross != s_shrineCross.end() ? crossingRoutePOI(cross->second) : "shrine")) {
			return; // next virtualTick walks it
		}
		snapToward(stand); // no route from here: today's no-route fallback, as walk_to_boat does
		beginShrineCrossing(bot, "virtual");
		return;
	}
	if (bot.travelPhase == "cross_shrine") {
		// NotActive mid-crossing = a live leg dropped its route (wake, hibernate): pick it up again.
		if (routeStatus == VirtualRouteStatus::NotActive && resumeShrineCrossing(bot, "virtual")) {
			return;
		}
		finishShrineCrossing(bot, "virtual"); // route walked (JustCompleted), or nothing left to walk
		return;
	}

	if (bot.travelPhase == "walk_to_boat") {
		// No source boat = nothing to walk to (matches today's behavior).
		if (bot.travelSrcBoatPos.x == 0) {
			bot.travelPhase = "at_boat";
			bot.travelWaitUntil = OTSYS_TIME() + uniform_random(3, 10) * 1000LL;
			return;
		}
		// Phase C: walk source city route waypoint-by-waypoint. Pattern mirrors live
		// doTraveling walk_to_boat (bot_engine.cpp ~line 12779-12783): destination key
		// is s_travelSrcPOI ("boat"/"carpet", default "boat"), fallback "temple".
		// #383: the live short-end ladder ([TRAVEL_LOOP]: retry / walk / rescue / board) has no twin
		// here because this walker cannot end short: virtualTickCityRoute snaps to each waypoint in
		// turn, with no 200-tile guard and no floor check, so a route always completes (the snap to
		// its first waypoint is the virtual counterpart of the live rescue jump).
		if (routeStatus == VirtualRouteStatus::JustCompleted) {
			// Mirror live AI bot_engine.cpp:12710-12720: mark this route's source as tried
			// so the next NotActive tick picks a different POI via findBestRouteSource.
			auto srcIt = s_lastRouteSource.find(bot.guid);
			if (srcIt != s_lastRouteSource.end() && !srcIt->second.empty()) {
				bot.triedRouteSources.insert(srcIt->second);
				s_lastRouteSource.erase(srcIt);
			}
			// Live handler (bot_engine.cpp:12738) only transitions to at_boat when
			// dist <= 3 to the actual boat NPC. If route ends farther away (e.g.
			// "temple" fallback route ends at temple, not boat), DON'T transition;
			// next virtualTick will retry with a different route source.
			//
			// #121: "the boat NPC" is where the authored route to the boat/carpet POI ENDS,
			// not travelSrcBoatPos. travel_positions holds where a boat DROPS you, which is
			// usually beside the captain but not always: in Yalahar you arrive on the z6 dock
			// (32816,31272,6) while Karith stands up the ladder at (32818,31278,5), and all 13
			// Yalahar `*~boat` routes end at (32815,31278,5) -- Chebyshev 6 and one floor away.
			// The live handler already measures against the route's last waypoint
			// (s_lastRouteEndPos, bot_travel.cpp); this twin did not, so no hibernated bot
			// could ever board in Yalahar. It walked every *~boat route, then the temple
			// fallback (which resets the tried-source set), then the boat routes again --
			// forever, with nothing to time it out.
			const std::string boatPOI = s_travelSrcPOI.count(bot.guid) ? s_travelSrcPOI[bot.guid] : "boat";
			const bool walkedBoatRoute = bot.lastRouteDestination == boatPOI;
			int32_t dist = std::max(
				std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(bot.travelSrcBoatPos.x)),
				std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(bot.travelSrcBoatPos.y)));
			if (walkedBoatRoute || (dist <= 3 && bot.currentPos.z == bot.travelSrcBoatPos.z)) {
				bot.travelPhase = "at_boat";
				// #227: the live bot greets (3-10 s), names the destination (2-4 s) and says yes (1-2 s)
				// before it boards; the twin waits the same total, with nobody to hear it. #291: Roshamuul
				// mode 1 only greets (the live hi-only dialogue), then teleports.
				const auto rosh = s_roshTrip.find(bot.guid);
				const bool hiOnly = rosh != s_roshTrip.end() && rosh->second.inbound && rosh->second.mode == 1;
				bot.travelWaitUntil = OTSYS_TIME()
					+ (uniform_random(3, 10) + (hiOnly ? 0 : uniform_random(2, 4) + uniform_random(1, 2))) * 1000LL;
			}
			return;
		}
		// No route loaded yet (NotActive). Try src-POI then temple fallback.
		std::string srcPOI = s_travelSrcPOI.count(bot.guid) ? s_travelSrcPOI[bot.guid] : "boat";
		if (loadCityRouteCore(bot, "", srcPOI) ||
			loadCityRouteCore(bot, "", "temple")) {
			return;  // route loaded; next virtualTick walks it
		}
		// No route — fall back to today's snap-to-boat behavior.
		snapToward(bot.travelSrcBoatPos);
		bot.travelPhase = "at_boat";
		bot.travelWaitUntil = OTSYS_TIME() + uniform_random(3, 10) * 1000LL;
	} else if (bot.travelPhase == "at_boat") {
		if (OTSYS_TIME() >= bot.travelWaitUntil) {
			s_travelTalkStep.erase(bot.guid); // #227: a live dialogue cut short by hibernation ends here
			// Virtual boat ride: instant teleport to destination boat position. #270/#253: never board
			// without a landing (twin of the live at_boat) -- the town switch below would otherwise
			// move the bot's town and leave the bot where it stood.
			ensureTravelLanding(bot, "virtual");
			if (bot.travelBoatPos.x > 0) {
				bot.currentPos = bot.travelBoatPos;
				noteTravelRestoreResult(bot, "sailed", "virtual");
			}
			// Mirror the live at_boat handler (bot_engine.cpp ~line 12565): update townId
			// and townName the moment the bot virtually arrives in the destination city.
			// Without this, woken bots show status "IDLE in <source-city>" while physically
			// sitting at the destination's boat dropoff — bot.townName is the stale source.
			if (bot.travelDestTownId > 0) {
				auto town = g_game().map.towns.getTown(bot.travelDestTownId);
				if (town) {
					bot.townId = bot.travelDestTownId;
					auto nameIt = travelTownNames_.find(bot.travelDestTownId);
					bot.townName = nameIt != travelTownNames_.end() ? nameIt->second : town->getName();
				}
			}
			closeRoshamuulTrip(bot, "landed", "virtual"); // #291: twin of the live board
			bot.travelPhase = "teleported";
			bot.travelWaitUntil = OTSYS_TIME() + uniform_random(2, 5) * 1000LL;
		}
	} else if (bot.travelPhase == "teleported") {
		if (OTSYS_TIME() >= bot.travelWaitUntil) {
			bot.travelPhase = "walk_from_boat";
		}
	} else if (bot.travelPhase == "walk_from_boat") {
		// Phase B: walk the destination city route waypoint-by-waypoint so a real
		// player walking near any intermediate waypoint can wake this bot mid-journey.
		// Pattern mirrors live doTraveling walk_from_boat (bot_engine.cpp ~line 12866-12872).
		if (routeStatus == VirtualRouteStatus::JustCompleted) {
			// Destination route walked to completion — bot virtually arrived.
			bot.travelPhase = "arrived";
		} else {
			// No route loaded yet (NotActive). Try arrival-POI → depot/temple chain.
			// s_travelDestPOI was set to "boat"/"carpet" at startTravel; #244: a restored journey has
			// none, and the POI is then read off the bot's position (same helper as the live handler).
			std::string arrivalPOI = travelArrivalPOI(bot, "virtual");
			// BOT_TRAVEL_ARRIVE_MIX — the twin of the live prepend in bot_travel.cpp. It reads the
			// SAME stored roll rather than making its own, so a bot woken mid-journey does not
			// change where it was heading (feedback_live_twin_must_match).
			const std::string arriveTarget = s_travelArriveTarget.count(bot.guid)
				? s_travelArriveTarget[bot.guid] : std::string("depot");
			if (arriveTarget != "depot") {
				if (loadCityRouteCore(bot, arrivalPOI, arriveTarget) ||
					loadCityRouteCore(bot, "", arriveTarget)) {
					noteTravelArrivalClass(arriveTarget);
					bot.travelDestVerified = true;
					return;
				}
				s_arriveFallbackCount++;
			}
			if (loadCityRouteCore(bot, arrivalPOI, "depot") ||
				loadCityRouteCore(bot, arrivalPOI, "temple") ||
				loadCityRouteCore(bot, "", "depot") ||
				loadCityRouteCore(bot, "", "temple")) {
				if (arriveTarget == "depot") {
					noteTravelArrivalClass(arriveTarget);
				}
				// Pre-set travelDestVerified so live AI's walk_from_boat handler
				// (bot_engine.cpp ~line 12808-12830) doesn't reset to walk_to_boat
				// when the woken bot is far from travelBoatPos. The virtual sim
				// skipped the at_boat→walk_from_boat position verification entirely.
				bot.travelDestVerified = true;
				return;  // route loaded; next virtualTick walks it
			}
			// No city route exists for this destination — fall back to today's behavior
			// (snap to temple POI, mark arrived). Keeps inter-city travel working even
			// for towns whose route tables are missing or malformed.
			Position destPos = bot.currentPos;
			auto poiIt = cityPOIs_.find(bot.travelDestTownId);
			if (poiIt != cityPOIs_.end()) {
				for (const auto &poi : poiIt->second) {
					if (poi.type == POIType::TEMPLE) { destPos = poi.pos; break; }
				}
			}
			snapToward(destPos);
			bot.travelPhase = "arrived";
		}
	} else if (bot.travelPhase == "arrived" || bot.travelPhase.empty()) {
		// Update townId/townName, clear travel state, transition to IDLE
		noteTravelRestoreResult(bot, "arrived", "virtual"); // #270
		if (bot.travelDestTownId > 0) {
			bot.townId = bot.travelDestTownId;
			auto nameIt = travelTownNames_.find(bot.travelDestTownId);
			if (nameIt != travelTownNames_.end()) {
				bot.townName = nameIt->second;
			}
		}
		// #282: twin of the live leg-2 hand-off -- the first leg of a two-leg Feyrist journey ends here.
		if (auto then = s_travelThenDest.find(bot.guid); then != s_travelThenDest.end()) {
			const uint32_t next = then->second;
			s_travelThenDest.erase(then);
			if (next != bot.townId) {
				botlog::debug("[SHRINE_VIA] bot='{}' leg2 from={} to={} side=virtual", bot.name, bot.townId, next);
				s_travelStartTime.erase(bot.guid);
				s_vtravelSimMs.erase(bot.guid);
				startTravel(bot, next);
				if (bot.state == BotAIState::TRAVELING) {
					return;
				}
			}
		}
		bot.travelDestTownId = 0;
		bot.travelPhase.clear();
		// #121: close this journey's clock, as the live "arrived" does; a later TRAVELING entry
		// that bypasses startTravel must not inherit it and hit the virtual ceiling at once.
		s_travelStartTime.erase(bot.guid);
		s_vtravelSimMs.erase(bot.guid);
		// #240: twin of the live "arrived" (bot_travel.cpp): a journey made FOR a hunt starts that
		// hunt's PREPARING here, in the destination town. This used to drop the hunt and go IDLE --
		// stranding its reservation (and, for a party leader, the whole party) -- because nothing in
		// the virtual sim ever travelled for a hunt; virtualTryStartPartyHunt now does.
		if (bot.pendingHuntAfterTravel && bot.huntScriptId > 0) {
			bot.pendingHuntAfterTravel = false;
			s_travelDestPOI.erase(bot.guid); s_travelSrcPOI.erase(bot.guid);
			s_travelArriveTarget.erase(bot.guid); s_lastRouteEndPos.erase(bot.guid);
			beginHuntPhase(bot, HuntPhase::PREPARING); // null-Player safe; sets HUNTING + prep state
			return;
		}
		bot.pendingHuntAfterTravel = false; // can't kick off hunt here; live AI or virtual reroll handles
		// A party leader whose journey lost its hunt (no pending flag) cannot lead any more.
		if (bot.isPartyHuntLeader && bot.partyHuntId > 0) {
			dissolveVirtualPartyHunt(bot.partyHuntId, "virtual_travel_no_hunt");
		}
		bot.state = BotAIState::IDLE;
		bot.nextRerollTime = OTSYS_TIME() + uniform_random(5, 15) * 1000LL;
	}
}

// #401: the hibernated twin of an NPC ride. The twin walks the leg by index (1 row / 5 s): while the index
// is ON a ride row the bot stands at the dock (that row's position), and on the step that passes it the bot
// is snapped to the ride's landing (`to`), as a portal snaps it, rather than to the next row's position: a
// bot woken in that window is placed where the passage put it and walks the next row from there, like the
// live leg after stepNpcRide. No dialog and no fare; counted in npcRideVirtual_ and logged per ride.
void BotEngine::virtualPassNpcRides(BotState &bot, const std::vector<Waypoint> &wps, size_t oldIdx, size_t newIdx, const char *leg) {
	if (newIdx <= oldIdx) {
		return;
	}
	for (size_t i = oldIdx; i < newIdx && i < wps.size(); ++i) {
		if (!botIsNpcTravel(wps[i])) {
			continue;
		}
		NpcTravelSpec spec;
		const bool parsed = botParseNpcTravel(wps[i].extraData, spec);
		npcRideVirtual_++;
		if (parsed && i + 1 == newIdx && newIdx < wps.size()) {
			bot.currentPos = spec.to;
			bot.lastPos = spec.to;
		}
		botlog::debug("[HUNT_NPC_TRAVEL] bot='{}' hunt={} leg={} wp={}/{} npc='{}' dest='{}' -> virtual at=({},{},{}) total_virtual={}",
			bot.name, bot.huntScriptId, leg, i + 1, wps.size(), parsed ? spec.npc : std::string("?"), parsed ? spec.say : std::string("?"),
			bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, npcRideVirtual_);
	}
}

// Phase 2: virtualAdvanceHunting — full HUNTING phase machine in pure memory.
// Mirrors live doHunting → doHuntPrepare/Travel/Patrol/Leaving/Resupply but skips depot/shop
// item simulation, monster scans, spell casts, etc. Time-based hunt completion.
void BotEngine::virtualAdvanceHunting(BotState &bot, int64_t elapsed_ms) {
	// HUNT_VT diagnostic (2026-06-10): capture phase at entry so end-of-fn can detect
	// transitions, and emit a [HUNT:STUCK] warn if this bot has been frozen in the
	// same phase > 30min (warn rate-limited per-bot to 1 per 5min).
	const int64_t huntVt_now = OTSYS_TIME();
	const HuntPhase huntVt_prevPhase = bot.huntPhase;
	HuntPhaseStamp &huntVt_stamp = huntPhaseEnteredMs_[bot.guid];
	if (huntVt_stamp.enteredMs == 0 || huntVt_stamp.phase != bot.huntPhase || huntVt_stamp.scriptId != bot.huntScriptId) {
		huntVt_stamp = { huntVt_now, bot.huntPhase, bot.huntScriptId }; // #231: entered live, or a new hunt
	}
	const int64_t huntVt_inPhaseMs = huntVt_now - huntVt_stamp.enteredMs;
	// #231: a watchdog for HUNTS -- not for a party member or a dweller that reaches this sim. And
	// PATROLLING has a clock of its own, huntEndTime (a party hunt patrols 2-3 h by design: Baelog
	// Stormpike's party read "stuck" for 2 h while its patrol index kept cycling): only a patrol 30 min
	// past ITS end is stuck. Every other phase has a <= 5-20 min budget, so 30 min in it is.
	const bool huntVt_patrolClock = bot.huntPhase == HuntPhase::PATROLLING && bot.huntEndTime > 0;
	const bool huntVt_overdue = huntVt_patrolClock ? huntVt_now > bot.huntEndTime + 1800 * 1000LL
	                                               : huntVt_inPhaseMs > 1800 * 1000LL;
	if (huntVt_overdue && bot.state == BotAIState::HUNTING && bot.huntScriptId > 0) {
		int64_t &huntVt_lastWarn = lastHuntStuckWarnMs_[bot.guid];
		if (huntVt_now - huntVt_lastWarn > 300000) {
			huntVt_lastWarn = huntVt_now;
			botlog::debug("[HUNT:STUCK] bot guid={} name='{}' huntPhase={} huntScriptId={} wpIdx={} prepStep={} in_phase_ms={}",
				bot.guid, bot.name, static_cast<int>(bot.huntPhase),
				bot.huntScriptId, bot.huntWaypointIdx, bot.prepareStep, huntVt_inPhaseMs);
		}
	}

	// Look up the active hunt script. If gone (reload, etc.), abort to IDLE.
	const HuntScript *script = nullptr;
	for (const auto &s : huntScripts_) {
		if (s.id == bot.huntScriptId) { script = &s; break; }
	}
	if (!script) {
		bot.huntScriptId = 0;
		bot.state = BotAIState::IDLE;
		bot.nextRerollTime = OTSYS_TIME() + 5000;
		return;
	}

	// ---- Absolute ceiling, mirroring doHunting's ---------------------------------------------
	// The virtual sim enforces NONE of the live per-phase budgets — it just walks the waypoint
	// index at VIRTUAL_MS_PER_WAYPOINT — so a hibernated bot's hunt could run past the ceiling
	// that doHunting applies unconditionally on every phase. huntStartTime is real wall-clock and
	// wakeBot never resets it, so such a bot was aborted on its FIRST live tick after waking,
	// whatever it happened to be doing: the virtual clock and the live clock had diverged, and the
	// live one ambushed it. Joint worst case over the enabled non-quest scripts is 4030s (2081
	// "Asura Palace Cave -2": 131 travel_to + 135 travel_from waypoints = 1330s of legs, plus a
	// 2400s patrol clock and 300s of resupply); 8 of 220 scripts exceeded the old 3600s ceiling.
	//
	// Raising HUNT_SAFETY_TIMEOUT to 5400 buys margin, but only this check makes the two clocks
	// agree. Same ceiling selection as bot_hunt.cpp's live site, so they cannot drift apart.
	{
		const int32_t vtSafetyTimeout = bot.isPartyHuntLeader
			? PARTY_SAFETY_TIMEOUT
			: (botScriptIsQuest(script) ? QUEST_SAFETY_TIMEOUT : HUNT_SAFETY_TIMEOUT);
		if (bot.huntStartTime > 0
		    && OTSYS_TIME() - bot.huntStartTime > vtSafetyTimeout * 1000LL) {
			botlog::debug("[HUNT:VT] guid={} name='{}' virtual safety timeout ({}s) in phase={} wpIdx={} — releasing hunt",
				bot.guid, bot.name, vtSafetyTimeout, static_cast<int>(bot.huntPhase), bot.huntWaypointIdx);
			if (bot.isPartyHuntLeader && bot.partyHuntId > 0) {
				dissolveVirtualPartyHunt(bot.partyHuntId, "virtual_safety_timeout");
			}
			// #97 twin: the virtual release already snaps the bot home (below), so a loop
			// here needs no extra action, only the same streak bookkeeping + signal.
			noteHuntAbortLoop(bot, bot.currentPos, "virtual safety timeout", true);
			// Terminal outcome, same teardown the virtual resupply-complete path performs.
			bot.followingCityRoute = false;
			bot.cityRouteWps.clear();
			bot.cityRouteIdx = 0;
			activeHunts_.erase(bot.huntScriptId);
			if (!script->spawnGroup.empty()) activeSpawnGroups_.erase(script->spawnGroup);
			// Snap the synthetic position home. Leaving it deep in a spawn would hand
			// chooseWakePosition a virtualPos it has to repair, and the bot is notionally done.
			if (auto town = g_game().map.towns.getTown(bot.townId)) {
				bot.currentPos = town->getTemplePosition();
				bot.lastPos = bot.currentPos;
			}
			bot.isRecoveryRoute = false;
			bot.recoveryWaypoints.clear();
			bot.huntScriptId = 0;
			bot.huntKillCount = 0;
			bot.huntTargetId = 0;
			bot.huntIgnoredMonsters.clear();
			bot.huntPatrolCycles = 0;
			bot.huntWaypointIdx = 0;
			bot.huntPhase = HuntPhase::PREPARING;  // reset for next hunt
			bot.huntResupplyPhase = 0;
			bot.huntResupplyStart = 0;
			bot.prepareStep = 0;
			bot.prepareWaitUntil = 0;
			bot.state = BotAIState::IDLE;
			bot.nextRerollTime = OTSYS_TIME();
			return;
		}
	}

	switch (bot.huntPhase) {
		case HuntPhase::PREPARING: {
			// Phase G: simulate the intra-city prep walks (temple→depot, depot→potions)
			// via city routes so a real player walking through the city can wake bots
			// during resupply. Mirrors live doHuntPrepare (bot_engine.cpp:11103-11465).
			// Hard timeouts (prepareWaitUntil + RESUPPLY_TIMEOUT) preserved as safety net.
			auto prepRouteStatus = virtualTickCityRoute(bot, elapsed_ms);
			if (prepRouteStatus == VirtualRouteStatus::StillWalking) return;
			virtualRepairInheritedPrepare(bot, "prepare"); // #368 item 2

			// Step transitions on JustCompleted (walk done) or wait expiry (dwell done).
			if (prepRouteStatus == VirtualRouteStatus::JustCompleted) {
				if (bot.prepareStep == 0) {
					bot.prepareStep = 1;
					bot.prepareWaitUntil = OTSYS_TIME() + uniform_random(30, 90) * 1000LL;
				} else if (bot.prepareStep == 2) {
					bot.prepareStep = 3;
					bot.prepareWaitUntil = OTSYS_TIME() + uniform_random(10, 60) * 1000LL;
				}
			} else if (bot.prepareWaitUntil > 0 && OTSYS_TIME() >= bot.prepareWaitUntil) {
				if (bot.prepareStep == 0) {
					// #240: the formation's initial dwell (virtualTryStartHunt / virtualTryStartPartyHunt
					// set step 0 + a 30-90 s wait) expired: clear it so the depot route below loads, as
					// RESUPPLYING already does. Without this nothing ever cleared it -- the route load
					// needs prepareWaitUntil == 0 -- and 85% of virtual PREPARING phases (3,078 of 3,603,
					// 2026-11-24..25) sat frozen where the hunt was picked until the 10-minute hard
					// timeout. That frozen window is where most party wakes found their team.
					bot.prepareWaitUntil = 0;
				} else if (bot.prepareStep == 1) {
					bot.prepareStep = 2;
					bot.prepareWaitUntil = 0;
				} else if (bot.prepareStep == 3) {
					// Live AI step 4 (exit walk) is conditional on can-reach-spawn check
					// that requires a Player object — skip to done in virtual sim. Live
					// AI on wake will do the right thing.
					bot.prepareStep = 5;
					bot.prepareWaitUntil = 0;
				}
			}

			bool prepDone = (bot.prepareStep >= 5);
			// Virtual sim walks 1 wp/5s — much slower than real-player movement (~5 tiles/s).
			// A 30-waypoint route takes 150s virtually vs <30s live. Double the live timeout
			// for the virtual path so typical resupply chains don't get cut short.
			if (bot.prepareStartTime > 0 &&
			    OTSYS_TIME() - bot.prepareStartTime > RESUPPLY_TIMEOUT * 1000LL * 2) {
				prepDone = true; // hard timeout safety net (doubled for virtual sim)
			}
			if (prepDone) {
				// Clear any leftover city route so TRAVEL_TO doesn't see stale state
				bot.followingCityRoute = false;
				bot.cityRouteWps.clear();
				bot.cityRouteIdx = 0;
				bot.prepareStep = 5;
				bot.prepareHasTarget = false;
				bot.huntWaypointIdx = 0;
				bot.huntPhase = HuntPhase::TRAVEL_TO;
				break;
			}

			// Load route for current walk step (only when not already routing and not dwelling).
			// Sets prepareHasTarget=true to match live AI behavior (bot_engine.cpp:11347) so
			// wake handoff doesn't enter live AI's POI-fallback re-load branch.
			if (prepRouteStatus == VirtualRouteStatus::NotActive && bot.prepareWaitUntil == 0) {
				if (bot.prepareStep == 0) {
					if (loadCityRouteCore(bot, "", "depot")) {
						bot.prepareHasTarget = true;
					} else {
						bot.prepareStep = 2;  // no depot route → skip to shop step
					}
				} else if (bot.prepareStep == 2) {
					if (loadCityRouteCore(bot, "depot", "potions") ||
						loadCityRouteCore(bot, "", "potions")) {
						bot.prepareHasTarget = true;
					} else {
						bot.prepareStep = 5;  // no shop route → done
					}
				}
			}
			break;
		}

		case HuntPhase::TRAVEL_TO: {
			if (script->travelToWaypoints.empty()) {
				// Snap directly to the patrol entry waypoint. Phase 4b: that entry is
				// phase-scattered (not always index 0) so hibernated bots entering the same
				// loop don't resume it in lockstep when they wake.
				bot.huntWaypointIdx = botPatrolEntryIdx(script->patrolWaypoints, *script);
				if (!script->patrolWaypoints.empty()) {
					bot.currentPos = script->patrolWaypoints[bot.huntWaypointIdx].pos;
				}
				bot.huntPatrolCycles = 0;
				bot.huntPhase = HuntPhase::PATROLLING;
				break;
			}
			// Phase 6: index-based, 1 waypoint per 5s.
			size_t newIdx = advanceWaypointIdx(bot.guid, bot.huntWaypointIdx, script->travelToWaypoints.size(), elapsed_ms);
			wpRankVirtual(bot, "TRAVEL_TO", script->travelToWaypoints, bot.huntWaypointIdx, newIdx); // #6: the twin's passes
			const size_t oldIdx = bot.huntWaypointIdx;
			bot.huntWaypointIdx = newIdx;
			if (newIdx < script->travelToWaypoints.size()) {
				bot.currentPos = script->travelToWaypoints[newIdx].pos;
			}
			virtualPassNpcRides(bot, script->travelToWaypoints, oldIdx, newIdx, "TRAVEL_TO"); // #401
			if (bot.huntWaypointIdx >= script->travelToWaypoints.size()) {
				// Phase 4b: phase-scattered patrol entry (see botPatrolEntryIdx).
				// Snap currentPos to the SAME waypoint, exactly like the empty-travel branch
				// above. Without this the index jumps to the scattered entry while currentPos
				// is still the last travel_to waypoint — the virtual twin of the live
				// landing/index mismatch. It self-corrects on the next virtual tick, but a
				// bot woken in that window is placed from a stale position.
				bot.huntWaypointIdx = botPatrolEntryIdx(script->patrolWaypoints, *script);
				if (!script->patrolWaypoints.empty()) {
					bot.currentPos = script->patrolWaypoints[bot.huntWaypointIdx].pos;
				}
				bot.huntPatrolCycles = 0;
				bot.huntPhase = HuntPhase::PATROLLING;
			}
			break;
		}

		case HuntPhase::PATROLLING: {
			// Time-based exit (per design: no virtual kill-counter advancement).
			//
			// QUESTS ONLY here. A quest's clock is an absolute deadline from the quest budget
			// table, not a lap-shaped one. For an ordinary hunt the decision is deferred to the
			// loop boundary below, mirroring live doHuntPatrol, so travel_from is entered from the
			// patrol's TERMINAL waypoint — the position the script is authored to continue from.
			//
			// The quest carve-out is EXPLICIT, not an accident of arithmetic. Deferring a quest
			// here would today be inert only because the largest patrol (291 wps) takes
			// 291 x VIRTUAL_MS_PER_WAYPOINT = 24 min virtually and so always wraps before the quest
			// clock could bite. That is a numeric coincidence, not a guarantee, and relying on one
			// is exactly what left a24c5b909 inert in production twice.
			if (bot.huntEndTime > 0 && OTSYS_TIME() >= bot.huntEndTime
			    && botScriptIsQuest(script)) {
				// Virtual party leader transitioning to LEAVING — dissolve party FIRST so
				// supports go IDLE before the leader's reroll could pick them up again.
				if (bot.isPartyHuntLeader && bot.partyHuntId > 0) {
					dissolveVirtualPartyHunt(bot.partyHuntId, "virtual_quest_clock");
				}
				bot.huntWaypointIdx = 0;
				bot.huntPhase = HuntPhase::LEAVING;
				break;
			}
			if (script->patrolWaypoints.empty()) {
				// Nothing to walk; immediately go to LEAVING
				// #193 virtual twin: the team rides home with the leader (followers mirror its
				// position) and disbands at the depot in RESUPPLYING — no dissolve here any more.
				if (bot.isPartyHuntLeader && bot.partyHuntId > 0) {
					partyReturnBegin(bot, "virtual_empty_wps", true);
				}
				bot.huntWaypointIdx = 0;
				bot.huntPhase = HuntPhase::LEAVING;
				break;
			}
			// Phase 6: index-based, 1 waypoint per 5s.
			size_t newIdx = advanceWaypointIdx(bot.guid, bot.huntWaypointIdx, script->patrolWaypoints.size(), elapsed_ms);
			wpRankVirtual(bot, "PATROL", script->patrolWaypoints, bot.huntWaypointIdx, newIdx); // #6: the twin's passes
			newIdx = dangerSkipPatrolIdx(bot, *script, newIdx, true);   // #96 virtual twin of the live skip
			bot.huntWaypointIdx = newIdx;
			if (newIdx < script->patrolWaypoints.size()) {
				bot.currentPos = script->patrolWaypoints[newIdx].pos;
			}
			if (bot.huntWaypointIdx >= script->patrolWaypoints.size()) {
				if (script->isQuest || script->scriptCategory == "quest") {
					// Quest patrol done — walk the authored return leg, mirroring the live
					// path. This used to drop straight to IDLE, skipping travel_from entirely.
					if (bot.isPartyHuntLeader && bot.partyHuntId > 0) {
						dissolveVirtualPartyHunt(bot.partyHuntId, "virtual_quest_patrol_complete");
					}
					bot.huntWaypointIdx = 0;
					bot.huntPhase = HuntPhase::LEAVING;
					break;
				}
				// Lap closed. THIS is where an ordinary hunt honours its clock, so the return leg
				// starts from the patrol's terminal waypoint rather than wherever the timer happened
				// to fall. Mirrors live doHuntPatrol's lapComplete branch.
				if (bot.huntEndTime > 0 && OTSYS_TIME() >= bot.huntEndTime) {
					// #193 virtual twin of the live LEAVING: keep the party, lead it home.
					if (bot.isPartyHuntLeader && bot.partyHuntId > 0) {
						partyReturnBegin(bot, "virtual_timer", true);
					}
					// advanceWaypointIdx can step from size-2 straight to size, in which case the
					// snap above was skipped and currentPos still holds an earlier waypoint. Land
					// the synthetic position ON the terminus, since that is the whole point of
					// deferring to the lap boundary and it is what a woken bot should resume from.
					bot.currentPos = script->patrolWaypoints.back().pos;
					bot.lastPos = bot.currentPos;
					bot.huntWaypointIdx = 0;
					bot.huntPhase = HuntPhase::LEAVING;
					break;
				}
				bot.huntPatrolCycles++;
				bot.huntWaypointIdx = 0;
			}
			break;
		}

		case HuntPhase::LEAVING: {
			if (script->travelFromWaypoints.empty()) {
				// No return route — skip straight to resupply at current position
				bot.huntWaypointIdx = 0;
				bot.huntResupplyStart = OTSYS_TIME();
				bot.huntResupplyPhase = 0;
				bot.prepareStep = 0;
				bot.prepareWaitUntil = OTSYS_TIME() + uniform_random(30, 90) * 1000LL;
				bot.huntPhase = HuntPhase::RESUPPLYING;
				break;
			}
			// Phase 6: index-based, 1 waypoint per 5s.
			size_t newIdx = advanceWaypointIdx(bot.guid, bot.huntWaypointIdx, script->travelFromWaypoints.size(), elapsed_ms);
			wpRankVirtual(bot, "LEAVING", script->travelFromWaypoints, bot.huntWaypointIdx, newIdx); // #6: the twin's passes
			const size_t oldIdx = bot.huntWaypointIdx;
			bot.huntWaypointIdx = newIdx;
			if (newIdx < script->travelFromWaypoints.size()) {
				bot.currentPos = script->travelFromWaypoints[newIdx].pos;
			}
			virtualPassNpcRides(bot, script->travelFromWaypoints, oldIdx, newIdx, "LEAVING"); // #401
			if (bot.huntWaypointIdx >= script->travelFromWaypoints.size()) {
				// BOT_TELEPORT_TILE_SAFETY Phase 2a-virtual. advanceWaypointIdx clamps to
				// totalSize (see its `std::min`), and on the tick it clamps, the guard above
				// (`newIdx < size()`) is false — so bot.currentPos was NEVER updated to the
				// route's end. Snap it to the last waypoint before handing off to RESUPPLYING,
				// then resync the town: without this a hibernated bot finishing a Feyrist
				// return enters RESUPPLYING with BOTH a stale position and townId=26, whose
				// depot/temple are back inside Feyrist. The live path gets the same repair in
				// the teleport-detection block; this is the hibernated half, which is the
				// dominant population.
				if (!script->travelFromWaypoints.empty()) {
					bot.currentPos = script->travelFromWaypoints.back().pos;
				}
				syncTownIdToPos(bot);
				bot.huntWaypointIdx = 0;
				if (bot.isRecoveryRoute && s_travelAfterRecovery.count(bot.guid)) {
					// #54 twin: the live recovery-complete teardown, then the journey goes on.
					activeHunts_.erase(bot.huntScriptId);
					if (!script->spawnGroup.empty()) activeSpawnGroups_.erase(script->spawnGroup);
					bot.recoveryWaypoints.clear();
					bot.isRecoveryRoute = false;
					bot.huntScriptId = 0;
					bot.huntPhase = HuntPhase::PREPARING;
					bot.state = BotAIState::IDLE;
					if (resumeTravelAfterRecovery(bot, "virtual")) {
						return;
					}
					break;
				}
				bot.huntResupplyStart = OTSYS_TIME();
				bot.huntResupplyPhase = 0;
				bot.prepareStep = 0;
				bot.prepareWaitUntil = OTSYS_TIME() + uniform_random(30, 90) * 1000LL;
				bot.huntPhase = HuntPhase::RESUPPLYING;
			}
			break;
		}

		case HuntPhase::RESUPPLYING: {
			// Phase G: same shop chain as PREPARING, different transition on done.
			// LEAVING set prepareStep=0 + prepareWaitUntil before entering this phase
			// (line ~3393), giving us the initial dwell at LEAVING terminus before walks.
			auto resupplyRouteStatus = virtualTickCityRoute(bot, elapsed_ms);
			if (resupplyRouteStatus == VirtualRouteStatus::StillWalking) return;
			virtualRepairInheritedPrepare(bot, "resupply"); // #368 item 1

			if (resupplyRouteStatus == VirtualRouteStatus::JustCompleted) {
				if (bot.prepareStep == 0) {
					bot.prepareStep = 1;
					bot.prepareWaitUntil = OTSYS_TIME() + uniform_random(30, 90) * 1000LL;
				} else if (bot.prepareStep == 2) {
					bot.prepareStep = 3;
					bot.prepareWaitUntil = OTSYS_TIME() + uniform_random(10, 60) * 1000LL;
				}
			} else if (bot.prepareWaitUntil > 0 && OTSYS_TIME() >= bot.prepareWaitUntil) {
				if (bot.prepareStep == 0) {
					// LEAVING's initial post-spawn dwell expired; clear so route loads.
					bot.prepareWaitUntil = 0;
				} else if (bot.prepareStep == 1) {
					bot.prepareStep = 2;
					bot.prepareWaitUntil = 0;
				} else if (bot.prepareStep == 3) {
					// Skip live's conditional exit walk (step 4) — virtual has no A* check
					bot.prepareStep = 5;
					bot.prepareWaitUntil = 0;
				}
			}

			// #193 virtual twin of doHuntResupply's depot disband: the team rode home on the
			// leader's position, so at the end of the depot dwell (step 1 -> 2, the live reroll
			// point) every follower is here — record them and disband. The resupply timeout is the
			// backstop, so a party can never be carried into the leader's IDLE reroll below.
			if (bot.isPartyHuntLeader && bot.partyHuntId > 0) {
				partyReturnBegin(bot, "virtual_resupply", true); // idempotent (e.g. hibernated mid-return)
				const bool vtResupplyTimedOut = bot.huntResupplyStart > 0
					&& OTSYS_TIME() - bot.huntResupplyStart > RESUPPLY_TIMEOUT * 1000LL * 2;
				if (bot.prepareStep >= 2 || vtResupplyTimedOut) {
					partyReturnNoteArrivals(bot, true);
					dissolveVirtualPartyHunt(bot.partyHuntId,
						bot.prepareStep >= 2 ? "party_return_depot" : "virtual_resupply_timeout");
				}
			}

			bool done = (bot.prepareStep >= 5);
			// Doubled timeout for virtual sim — same rationale as PREPARING (1 wp/5s
			// is slower than real-player movement, so the live 5-min cap aborts
			// typical 30-waypoint resupply chains prematurely).
			if (bot.huntResupplyStart > 0 &&
			    OTSYS_TIME() - bot.huntResupplyStart > RESUPPLY_TIMEOUT * 1000LL * 2) done = true;
			if (done && bot.huntScriptId > 0 && s_debugPinned.count(bot.guid) > 0) {
				// #276 virtual twin of finishResupplyAndReroll: a pinned bot (asleep only by an admin
				// `hibernate`) keeps its script and heads back out to the same hunt.
				bot.followingCityRoute = false;
				bot.cityRouteWps.clear();
				bot.cityRouteIdx = 0;
				const bool pinQuest = script->isQuest || script->scriptCategory == "quest";
				if (!pinQuest) { // a quest is shared and holds no reservation (tryStartHunt)
					activeHunts_[script->id] = bot.guid;
					if (!script->spawnGroup.empty()) activeSpawnGroups_[script->spawnGroup] = bot.guid;
				}
				bot.huntStartTime = OTSYS_TIME();
				bot.huntEndTime = pinQuest
					? botQuestHuntEndTime(bot.huntStartTime)
					: bot.huntStartTime + uniform_random(g_configManager().getNumber(BOT_HUNT_TIME_MIN_SEC),
						g_configManager().getNumber(BOT_HUNT_TIME_MAX_SEC)) * 1000LL;
				bot.huntKillCount = 0;
				bot.huntTargetId = 0;
				bot.huntIgnoredMonsters.clear();
				bot.huntPatrolCycles = 0;
				bot.huntWaypointIdx = 0;
				bot.huntResupplyPhase = 0;
				bot.huntResupplyStart = 0;
				bot.prepareStep = 5;
				bot.prepareWaitUntil = 0;
				bot.prepareHasTarget = false;
				bot.huntPhase = HuntPhase::TRAVEL_TO;
				botlog::debug("[PIN] resupply kept hunt bot='{}' guid={} script={} site=virtual", bot.name,
					bot.guid, script->id);
				break;
			}
			if (done) {
				// Clear any leftover city route + release reservation
				bot.followingCityRoute = false;
				bot.cityRouteWps.clear();
				bot.cityRouteIdx = 0;
				activeHunts_.erase(bot.huntScriptId);
				if (!script->spawnGroup.empty()) activeSpawnGroups_.erase(script->spawnGroup);
				s_huntAbortLoop.erase(bot.guid); // #97 twin: a completed virtual hunt ends the streak
				bot.huntScriptId = 0;
				bot.huntKillCount = 0;
				bot.huntTargetId = 0;
				bot.huntIgnoredMonsters.clear();
				bot.huntPatrolCycles = 0;
				bot.huntWaypointIdx = 0;
				bot.huntPhase = HuntPhase::PREPARING;  // reset for next hunt
				bot.huntResupplyPhase = 0;
				bot.huntResupplyStart = 0;
				bot.prepareStep = 0;
				bot.prepareWaitUntil = 0;
				bot.state = BotAIState::IDLE;
				bot.nextRerollTime = OTSYS_TIME();  // fire reroll immediately on next virtualTick
				break;
			}

			// Load route for current walk step. prepareHasTarget=true matches live AI
			// (bot_engine.cpp:11347) so wake handoff doesn't re-load via POI fallback.
			if (resupplyRouteStatus == VirtualRouteStatus::NotActive && bot.prepareWaitUntil == 0) {
				if (bot.prepareStep == 0) {
					if (loadCityRouteCore(bot, "", "depot")) {
						bot.prepareHasTarget = true;
					} else {
						bot.prepareStep = 2;
					}
				} else if (bot.prepareStep == 2) {
					if (loadCityRouteCore(bot, "depot", "potions") ||
						loadCityRouteCore(bot, "", "potions")) {
						bot.prepareHasTarget = true;
					} else {
						bot.prepareStep = 5;
					}
				}
			}
			virtualResupplyStallTick(bot); // #98 twin: a state inherited from the live machine that never moves
			break;
		}
	}

	// HUNT_VT diagnostic (2026-06-10): detect phase transition this call. Captures
	// the "code says yes, runtime says no" discrepancy: lets us see whether
	// virtualAdvanceHunting actually transitions phases for hibernated bots in
	// steady state. Only the switch-driven transitions reach this point; early
	// returns (StillWalking, script-vanished) don't change huntPhase so they don't
	// need logging. Note: RESUPPLYING done resets huntPhase=PREPARING + state=IDLE,
	// so the transition log will show 4→0 there.
	if (bot.huntPhase != huntVt_prevPhase) {
		huntPhaseEnteredMs_[bot.guid] = { huntVt_now, bot.huntPhase, bot.huntScriptId };
		// 2026-06-10 fix: clear leftover-ms on phase transition. Without this, a remainder
		// from the previous phase (up to 4999ms) carries over and gives the new phase's first
		// wp a head-start of up to ~half a waypoint. Sonnet-flagged inaccuracy; one-line fix.
		waypointLeftoverMs_.erase(bot.guid);
		botlog::debug("[HUNT:VT] bot guid={} name='{}' phase {}->{}  huntScriptId={} wpIdx={} state={} prev_in_phase_ms={}",
			bot.guid, bot.name,
			static_cast<int>(huntVt_prevPhase), static_cast<int>(bot.huntPhase),
			bot.huntScriptId, bot.huntWaypointIdx, static_cast<int>(bot.state),
			huntVt_inPhaseMs);
	}
}

// Phase 3: virtualAdvancePartyHunt — EK leader runs virtualAdvanceHunting;
// follower bots shadow leader's currentPos with deterministic per-bot offset.
void BotEngine::virtualAdvancePartyHunt(BotState &bot, int64_t elapsed_ms) {
	if (bot.isPartyHuntLeader) {
		// Leader runs the hunting state machine; team-cascade in proximity loop
		// keeps members synchronized at wake/hibernate boundaries.
		virtualAdvanceHunting(bot, elapsed_ms);
		return;
	}

	// Follower: mirror leader's position with deterministic offset (avoid stacking on same tile).
	if (bot.partyHuntId == 0 || bot.partyLeaderGuid == 0) {
		// Party state corrupted — exit gracefully
		const uint32_t staleId = bot.partyHuntId;
		s_botToPartyHunt.erase(bot.guid);
		bot.state = BotAIState::IDLE;
		bot.partyHuntId = 0;
		bot.nextRerollTime = OTSYS_TIME() + 5000;
		sendExPartyMemberHome(bot, staleId, "support_stale"); // #250 twin of doPartyHunt
		return;
	}

	auto leaderIt = guidToIndex_.find(bot.partyLeaderGuid);
	if (leaderIt == guidToIndex_.end()) {
		// Leader not registered — dissolve from this side
		const uint32_t staleId = bot.partyHuntId;
		s_botToPartyHunt.erase(bot.guid);
		bot.state = BotAIState::IDLE;
		bot.partyHuntId = 0;
		bot.partyLeaderGuid = 0;
		bot.partyRole = 0;
		bot.nextRerollTime = OTSYS_TIME() + 5000;
		sendExPartyMemberHome(bot, staleId, "support_exit"); // #250 twin of exitPartyHuntMode
		return;
	}

	const auto &leader = bots_[leaderIt->second];
	int32_t offsetX = static_cast<int32_t>(bot.guid % 5) - 2;        // -2..+2
	int32_t offsetY = static_cast<int32_t>((bot.guid >> 4) % 5) - 2; // -2..+2
	bot.currentPos.x = static_cast<uint16_t>(static_cast<int32_t>(leader.currentPos.x) + offsetX);
	bot.currentPos.y = static_cast<uint16_t>(static_cast<int32_t>(leader.currentPos.y) + offsetY);
	bot.currentPos.z = leader.currentPos.z;
	// Keep follower's own state synced to leader's high-level state for visual coherence
	if (leader.state == BotAIState::HUNTING || leader.state == BotAIState::PARTY) {
		bot.huntPhase = leader.huntPhase;
	}
}

// Phase 3: virtualAdvanceAdvStone — overlay phase machine for the dungeon trip.
// Uses kAdventurerStoneForcefield/kAdventurerStoneDest from the top-of-file anon namespace.
void BotEngine::virtualAdvanceAdvStone(BotState &bot, int64_t elapsed_ms) {
	// Whole-trip backstop (shared with the live doAdventurerStone). Before the 2026-11-23 dwell
	// fix below, a hibernated bot needed ~a day to leave the island; this caps any future
	// regression of the same shape at one trip budget.
	bool deadlineExit = false;
	if (bot.advStonePhase != 2 && advStoneTripOverdue(bot.guid)) {
		bot.advStonePhase = 2;
		deadlineExit = true;
	}
	if (bot.advStonePhase == 0) {
		// Phase 6: index-based, 1 waypoint per 5s along the dungeon route.
		size_t newIdx = advanceWaypointIdx(bot.guid,
			static_cast<size_t>(bot.advStoneRouteIdx),
			adventurerStoneRoute_.size(), elapsed_ms);
		bot.advStoneRouteIdx = static_cast<uint16_t>(newIdx);
		if (newIdx < adventurerStoneRoute_.size()) {
			bot.currentPos = adventurerStoneRoute_[newIdx].pos;
		}

		// Phase 5d: check past-end FIRST (before idle-trigger). Without this, idleAt
		// near route end could fire dwell with idx already >= size(), producing the
		// "wp 17/16" cosmetic mismatch. pickAdventurerStoneIdleIdx guarantees idleAt
		// < size()-1 so this is safe.
		if (bot.advStoneRouteIdx >= adventurerStoneRoute_.size()) {
			bot.advStonePhase = 2;
			return;
		}
		// Reached chosen idle waypoint? transition to dwelling.
		// Phase 5b: dwell shortened from 5-30 min to 1-3 min so bots visibly cycle
		// through the dungeon rather than appearing "stuck" at one waypoint.
		//
		// ONCE per visit, exactly like the live trip (doAdventurerStone tests `==` and its dwell
		// expiry bumps advStoneRouteIdx past idleAt). This used to test `>=`: the dwell expiry
		// left the index ON idleAt, the next ~100 ms tick moved it 2 % of a 5 s waypoint, the
		// test was still true and the bot dwelt again for 60-300 s. One waypoint per ~50 dwells:
		// leaving the island took about a day, and the idle population climbed 145 -> 455 of 500
		// over 16 h. The dwell expiry below now also steps past idleAt, mirroring live.
		if (bot.advStoneIdleAt > 0 && bot.advStoneRouteIdx == bot.advStoneIdleAt
		    && bot.advStoneDwellUntil == 0) {
			bot.advStonePhase = 1;
			// Mirror live durations exactly (advStoneDwellSecs handles test-mode clamp +
			// per-mode chest/dummy/idle ranges via config). Sim doesn't model walk-to-target
			// for mode 1/2; just uses the appropriate dwell range for timing parity.
			bot.advStoneDwellUntil = OTSYS_TIME() + advStoneDwellSecs(bot.advStoneDwellMode) * 1000LL;
			// BOT_LIVENESS_PACK Phase A.5 fix: when sub-activity is chest (mode 1) or
			// dummy (mode 2), snap currentPos to the chosen target tile so wake places
			// the bot at the chest/dummy, not at the route node. Previously the bot
			// virtually "dwelt" at the idle waypoint while supposedly at the chest —
			// player teleporting to the island would see the bot at WP 17 instead of
			// next to the reward chest. chooseWakePosition's kUnsafeWakeMask validates
			// and walks back to a safe nearby tile if the target is unsafe.
			if (bot.advStoneDwellMode != 0 && bot.advStoneDwellTarget.x > 0) {
				bot.currentPos = bot.advStoneDwellTarget;
			}
			return;
		}
	} else if (bot.advStonePhase == 1) {
		// Dwelling at chosen route waypoint (or chest/dummy target per Phase A.5 sync above)
		if (OTSYS_TIME() >= bot.advStoneDwellUntil) {
			bot.advStonePhase = 0; // resume route to forcefield
			bot.advStoneDwellUntil = 0;
			// Mirror live's `advStoneRouteIdx++` at dwell expiry: the walk-out resumes from the
			// waypoint AFTER idleAt, so the once-per-visit dwell test above cannot re-fire.
			// Drop the walker's leftover too, so the walk-out starts on a whole waypoint.
			bot.advStoneRouteIdx = static_cast<uint16_t>(bot.advStoneIdleAt + 1);
			waypointLeftoverMs_.erase(bot.guid);
			// Resume from the idle route waypoint position (so the route walker picks
			// up cleanly from idleAt rather than from the chest/dummy tile, which is
			// off-route). chooseWakePosition + the route walker handle the geometry.
			if (bot.advStoneDwellMode != 0
			    && bot.advStoneIdleAt < adventurerStoneRoute_.size()) {
				bot.currentPos = adventurerStoneRoute_[bot.advStoneIdleAt].pos;
			}
			// Mirror the live dwell-expiry cleanup (doAdventurerStone phase 1):
			// release the chest/dummy sub-activity at dwell end. Without this the
			// stale mode survives the walk-out — the >=idleAt dwell trigger above
			// re-snaps to the stale chest/dummy target for ANOTHER full chest/dummy
			// duration, the bot keeps occupying a chest/dummy cap slot, and
			// filterClaimedByOtherBots keeps the tile claimed. Walk-out re-dwells
			// now run as short mode-0 waypoint pauses instead. A bot woken during
			// walk-out also no longer walks BACK to the chest/dummy in live.
			bot.advStoneDwellMode = 0;
			bot.advStoneDwellWeaponId = 0;
			bot.advStoneDwellTarget = Position();
		}
	} else if (bot.advStonePhase == 2) {
		// Snap to forcefield then back to start-town temple (mimics MoveEvent teleport)
		bot.currentPos = kAdventurerStoneForcefield;
		bot.currentPos = advStoneHomeTemple(bot.advStoneStartTownId, bot.currentPos);
		botlog::debug("[ADVSTONE] exit reason={} bot={} virtual=1 town={}",
			deadlineExit ? "deadline" : "done", bot.name, bot.advStoneStartTownId);
		syncTownIdToPos(bot); // the temple, not the island (findNearestTown reads that as Rookgaard)
		advStoneTripDeadline_.erase(bot.guid);
		bot.advStoneActive = false;
		bot.advStonePhase = 0;
		bot.advStoneRouteIdx = 0;
		bot.advStoneIdleAt = 0;
		bot.advStoneDwellUntil = 0;
		bot.advStoneDeadline = 0;
		bot.advStoneDwellMode = 0;
		bot.advStoneDwellWeaponId = 0;
		bot.advStoneDwellTarget = Position();
		// 2026-06-10 fix: mirror endAdventurerStoneTrip — allow this bot to re-pick
		// AdvStone on its next POI roll without waiting for full visitedPOIs cycle.
		// Keeps v2 simulator and live engine paths in sync.
		bot.visitedPOIs.erase("adventurer_stone");
		bot.state = BotAIState::IDLE;
		bot.nextRerollTime = OTSYS_TIME() + uniform_random(30, 120) * 1000LL;
	}
}

// #264: see the declaration. getTravelPosition picks a random boat/carpet; only its existence
// matters here.
bool BotEngine::huntTownTravelPossible(uint32_t fromTown, const HuntScript& script) {
	if (script.townId == 0 || script.townId == fromTown) return false;
	return hasTravelAccess(fromTown) && hasTravelAccess(script.townId); // #282: a shrine stand counts
}

// Phase 3: virtualTryStartHunt — null-Player-safe mirror of tryStartHunt's selection
// path. Picks an eligible script by level + vocation_mask (#406) + reservation status, reserves
// it, and sets up hunt state. Skips the live path's teleport/waypoint setup —
// the virtual ticker walks waypoints from currentPos at 4 tiles/sec.
bool BotEngine::virtualTryStartHunt(BotState &bot, bool warmStart) {
	if (bot.cachedLevel == 0) return false; // no cached level → can't filter

	int32_t level = static_cast<int32_t>(bot.cachedLevel);
	std::string wantedCategory = bot.isQuestBot ? "quest" : "hunt";

	// #40: the virtual twin records into the same `why` ring as the live pick.
	WhyRec* why = whyBegin(bot, WhyWhat::Hunt);
	if (why) why->level = level;
	std::vector<const HuntScript *> eligible;
	// #8: the live pick's filter. A hibernated bot keeps its Player in hibernationPool_ (inventory and
	// level intact), so the profile is the same one the live pick builds; no Player -> no filter.
	auto hurtPlayer = bot.getPlayer();
	if (!hurtPlayer) hurtPlayer = getHibernatedBotPlayer(bot.guid);
	const BotHurtProfile hurt = botHurtProfile(bot, hurtPlayer);
	s_immuneHunt60s.picks++;
	s_vocMask60s.picks++;
	auto match = [&](const HuntScript &s, const std::string &cat) {
		auto no = [&](WhyReason r) {
			if (why) why->reject(s.id, r);
			return false;
		};
		if (!s.enabled) return no(WR_DISABLED);
		if (s.patrolWaypoints.empty()) return no(WR_NO_PATROL);
		if (s.scriptCategory != cat) return no(WR_CATEGORY);
		if (!scriptVocAllows(bot, s, true)) return no(WR_VOC_MASK); // #406: twin of the live pick
		if (s.levelMin > 0 && level < static_cast<int32_t>(s.levelMin)) return no(WR_LEVEL_LOW);
		if (s.levelMax > 0 && level > static_cast<int32_t>(s.levelMax)) return no(WR_LEVEL_HIGH);
		// #8: a target type it cannot damage. #392: ahead of the reservation checks, as in the live pick, so
		// `why` shows cant_hurt while the hunt is taken. All plain rejects: the eligible set is unchanged.
		if (!scriptTargetsHurtable(hurt, s, true)) return no(WR_CANT_HURT);
		// Quests are shared under a cooldown, not reserved — mirrors live tryStartHunt.
		if (s.isQuest || s.scriptCategory == "quest") {
			if (botQuestOnCooldown(s.id)) return no(WR_QUEST_CD);
		} else {
			if (activeHunts_.count(s.id)) return no(WR_RESERVED);
			if (!s.spawnGroup.empty() && activeSpawnGroups_.count(s.spawnGroup)) return no(WR_SPAWN_GROUP);
		}
		if (isScriptPlayerClaimed(s.id, s.spawnGroup)) return no(WR_PLAYER_CLAIM); // player spawn-claim
		if (isScriptHuntRepelled(s)) return no(WR_REPELLED); // hunt-flagged player nearby
		if (dangerWantsParty(s.id)) { dangerAvoidPick_++; return no(WR_DANGER_PARTY); } // #96: party-only now
		if (isScriptDeathAvoided(bot.guid, s)) return no(WR_DEATH_AVOID); // #99 death loop: avoided type / death spot
		if (seasonHuntClosed(s)) return no(WR_SEASON_CLOSED); // #67: its MWC portal is not open today (twin of the live pick)
		// Empty targetNames is allowed for non-quest hunts — bot attacks all monsters during PATROLLING.
		return true;
	};
	for (const auto &script : huntScripts_) {
		if (match(script, wantedCategory)) eligible.push_back(&script);
	}
	// Quest bots fall back to regular hunts if no quests are available
	if (eligible.empty() && bot.isQuestBot) {
		if (why) { // the fallback pass is the one that decides: record it instead
			*why = WhyRec {};
			why->atMs = OTSYS_TIME();
			why->what = WhyWhat::Hunt;
			why->virt = true;
			why->level = level;
			why->questFallback = true;
		}
		for (const auto &script : huntScripts_) {
			if (match(script, "hunt")) eligible.push_back(&script);
		}
	}
	if (why) {
		why->considered = static_cast<uint16_t>(std::min<size_t>(huntScripts_.size(), UINT16_MAX));
		why->eligible = static_cast<uint16_t>(std::min<size_t>(eligible.size(), UINT16_MAX));
		if (eligible.empty()) fmt::format_to_n(why->result, sizeof(why->result) - 1, "no eligible hunt");
	}
	if (eligible.empty()) {
		// BOT_TEST_HARNESS: virtual twin of the live tryStartHunt decide hook.
		if (audFor(AUD_DECIDE, bot.guid)) [[unlikely]] {
			botAudDecide(bot, "hunt", "none", 0, "virtual=1 eligible=0");
		}
		return false;
	}

	// Player-proximity weighting (2026-06-15): bias toward hunts whose patrol waypoints are
	// near a real-player / cast-watched-bot anchor. Empty-anchor / disabled → uniform (unchanged).
	const HuntScript *selected;
	if (!livenessCfg_.proxEnabled || currentAnchorPts_.empty()) {
		selected = eligible[uniform_random(0, static_cast<int>(eligible.size()) - 1)];
	} else {
		std::vector<int32_t> w(eligible.size());
		std::vector<int32_t> dist(eligible.size());
		std::vector<uint32_t> cam(eligible.size(), 0);   // #303: camera that earned the bonus (0 = real)
		for (size_t i = 0; i < eligible.size(); ++i) {
			dist[i] = sampledMinChebForScript(*eligible[i], bot.guid, &cam[i]);
			w[i] = livenessCfg_.proxBaselineWeight + proximityBonus(dist[i]);
			if (dist[i] >= 0 && dist[i] <= livenessCfg_.proxNearTiles) s_proxHuntNearEligible++;
		}
		const size_t pick = weightedPick(w);
		selected = eligible[pick];
		proxCamCharge(cam[pick], bot.guid, dist[pick], livenessCfg_.proxMidTiles);
		recordProxSelection(dist[pick], "hunt", bot.guid, selected->name);
		// Reservation-throttle diagnostic: count near-player scripts already reserved.
		for (const auto &s : huntScripts_) {
			if (!s.enabled || s.patrolWaypoints.empty() || s.scriptCategory != wantedCategory) continue;
			if (!huntVocMaskAllows(s.vocationMask, getBaseVocation(bot.vocationId))) continue; // #406, uncounted
			if (s.levelMin > 0 && level < static_cast<int32_t>(s.levelMin)) continue;
			if (s.levelMax > 0 && level > static_cast<int32_t>(s.levelMax)) continue;
			if (!(activeHunts_.count(s.id) || (!s.spawnGroup.empty() && activeSpawnGroups_.count(s.spawnGroup)) || isScriptPlayerClaimed(s.id, s.spawnGroup))) continue;
			const int32_t d = sampledMinChebForScript(s);
			if (d >= 0 && d <= livenessCfg_.proxNearTiles) s_proxHuntNearReserved++;
		}
	}

	if (why) {
		why->chosenId = selected->id;
		fmt::format_to_n(why->chosen, sizeof(why->chosen) - 1, "{}", selected->name);
	}

	// BOT_TEST_HARNESS: virtual twin of the live tryStartHunt decide hook.
	if (audFor(AUD_DECIDE, bot.guid)) [[unlikely]] {
		botAudDecide(bot, "hunt", fmt::format("{}:{}", selected->id, selected->name),
			static_cast<int64_t>(eligible.size()),
			fmt::format("virtual=1 prox={} town={}", (livenessCfg_.proxEnabled && !currentAnchorPts_.empty()) ? 1 : 0,
				selected->townId));
	}

	// Reserve (hunts) or stamp the shared-quest cooldown
	const bool selectedIsQuest = selected->isQuest || selected->scriptCategory == "quest";
	if (selectedIsQuest) {
		botStampQuestStart(selected->id);
	} else {
		activeHunts_[selected->id] = bot.guid;
		if (!selected->spawnGroup.empty()) activeSpawnGroups_[selected->spawnGroup] = bot.guid;
	}

	// Set up hunt state — mirrors live tryStartHunt but skips engine ops
	bot.huntScriptId = selected->id;
	logHuntAssign(bot, selected->id);
	bot.huntTownId = selected->townId;
	bot.huntStartTime = OTSYS_TIME();
	bot.huntEndTime = selectedIsQuest
		? botQuestHuntEndTime(bot.huntStartTime)
		: bot.huntStartTime + uniform_random(g_configManager().getNumber(BOT_HUNT_TIME_MIN_SEC), g_configManager().getNumber(BOT_HUNT_TIME_MAX_SEC)) * 1000LL;
	bot.huntKillCount = 0;
	bot.huntWaypointIdx = 0;
	bot.huntPatrolCycles = 0;
	bot.huntTargetId = 0;
	bot.huntChaseFailCount = 0;
	bot.huntIgnoredMonsters.clear();
	bot.huntWaypointSkipCount = 0;

	// #264: a hunt in another town is travelled to first, as tryStartHunt and both party starts do.
	// This used to prepare where the bot stood and "walk" the other town's travel_to by index --
	// 500-1,300 tiles of abstraction, with depot and shops in the wrong town -- so a bot woken on
	// the way stood somewhere no player could have walked to. The virtual travel sim boards and
	// lands (both docks), and its "arrived" begins this hunt's PREPARING in the script's town
	// (pendingHuntAfterTravel). Only with a boat/carpet at both ends (huntTownTravelPossible);
	// otherwise the old in-place prepare, and the live redirect (redirectHuntToScriptTown) still
	// sends a woken bot on its way.
	const bool crossTown = selected->townId != 0 && selected->townId != bot.townId
		&& selected->scriptCategory != "traveling";
	if (crossTown && !warmStart && huntTownTravelPossible(bot.townId, *selected)) {
		const uint32_t fromTown = bot.townId;
		bot.pendingHuntAfterTravel = true;
		startTravel(bot, selected->townId); // TRAVELING; resets the prep scratch state
		s_vsoloStartTravel++;
		botlog::debug("[HUNT_TOWN_TRAVEL] site=virtual_solo bot='{}' script={} from_town={} to_town={} state={} at=({},{},{})",
			bot.name, selected->id, fromTown, selected->townId, botStateName(bot.state),
			bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		return true;
	}
	if (warmStart) {
		// #482: not a journey decision -- the caller places the bot in the hunt directly.
	} else if (crossTown) {
		s_vsoloStartNoBoat++;
	} else {
		s_vsoloStartLocal++;
	}

	// Same town (or no boat at one end): PREPARING here (live path uses beginHuntPhase; we
	// replicate the timer setup).
	bot.state = BotAIState::HUNTING;
	bot.huntPhase = HuntPhase::PREPARING;
	bot.prepareStartTime = OTSYS_TIME();
	bot.prepareStep = 0;
	bot.prepareWaitUntil = OTSYS_TIME() + uniform_random(30, 90) * 1000LL;
	bot.prepareHasTarget = false;
	botlog::debug("[BotEngine] virtual: bot guid={} starting hunt '{}' (town {}, level {}{})",
		bot.guid, selected->name, selected->townId, level, crossTown ? ", cross-town without a boat" : "");
	return true;
}

// Phase 3: virtualTryStartPartyHunt — null-Player-safe mirror of tryStartPartyHunt.
// Hibernated EK rolls into party-hunt window → form a "virtual party" entirely in static
// maps + BotState fields. No wakeBot, no Party::create, no internalTeleport. Supports
// stay hibernated; their virtualAdvancePartyHunt pins their currentPos to the leader.
// On observe (cast viewer / proximity / admin cmd), wakeBot's cascade materializes the
// whole team together via materializeCanaryParty.
bool BotEngine::virtualTryStartPartyHunt(BotState &bot, int32_t forceScriptId) {
	// ROUND2 E: ANY vocation may initiate, and the leader is ELECTED (EK > RP > initiator) using
	// the SAME shared helpers as the live path — recruitment shape and election order live in one
	// place so the two formation twins cannot drift. This is the dominant path: ~95% of parties
	// form here, so a change that only touched the live side would be largely inert in production.
	if (bot.partyHuntId > 0 || s_botToPartyHunt.count(bot.guid)) return false;
	if (bot.cachedLevel == 0) return false;
	const int32_t initLevel = static_cast<int32_t>(bot.cachedLevel);
	if (initLevel < PARTY_HUNT_MIN_LEVEL) return false;

	botlog::debug("[BotEngine] PARTYHUNT-VTRY: '{}' lv{} voc={} (forced={})",
		bot.name, initLevel, getBaseVocation(bot.vocationId), forceScriptId);

	size_t rosterBestEd = 0, rosterBestMs = 0, rosterBestRp = 0, rosterBestMk = 0;
	// #263: hibernated recruits only. This party stays in the virtual sim until its leader's wake
	// cascades it into the world; an awake recruit had no live leader to follow and left on its first
	// tick (at boot, with most bots still awake, parties materialized 1-3 members short).
	const PartyRoster roster = recruitPartyRoster(bot, initLevel, forceScriptId != 0, &rosterBestEd, &rosterBestMs, &rosterBestRp, &rosterBestMk,
		/*hibernatedOnly=*/true);
	const uint32_t leaderGuid = electPartyLeader(roster, bot.guid);
	if (roster.supportCount(leaderGuid) == 0) {
		botlog::debug("[BotEngine] PARTYHUNT-VFAIL: '{}' no supports (target={} best ed={}, ms={}, rp={}, mk={})",
			bot.name, roster.target, rosterBestEd, rosterBestMs, rosterBestRp, rosterBestMk);
		return false;
	}

	// BOT_PARTY_CAP: same gate, same position (post-election, pre-mutation). The virtual path is
	// ~95%% of formations, so a live-only cap would be nearly inert in production.
	if (forceScriptId == 0 && !partyCapAllows(1 + static_cast<uint32_t>(roster.supportCount(leaderGuid)), "virtual")) {
		return false;
	}

	// No wake obligations here — everyone stays hibernated. The elected leader is simply the
	// BotState that receives the hunt fields and isPartyHuntLeader.
	BotState* leaderPtr = &bot;
	if (leaderGuid != bot.guid) {
		auto it = guidToIndex_.find(leaderGuid);
		if (it == guidToIndex_.end()) {
			return false;
		}
		leaderPtr = &bots_[it->second];
		if (leaderPtr->cachedLevel == 0) {
			leaderPtr = &bot; // demote: no usable level for the elected leader
		}
	}
	BotState& leader = *leaderPtr;
	const uint32_t initiatorGuid = bot.guid;
	const int32_t leaderLevel = static_cast<int32_t>(leader.cachedLevel);

	// The elected leader may itself be running a virtualSim hunt — release it before it takes the
	// party script, exactly as setupVirtualSupport does for supports.
	if (leader.guid != initiatorGuid && leader.huntScriptId > 0) {
		activeHunts_.erase(leader.huntScriptId);
		for (const auto& hs : huntScripts_) {
			if (hs.id == leader.huntScriptId && !hs.spawnGroup.empty()) {
				activeSpawnGroups_.erase(hs.spawnGroup);
				break;
			}
		}
		leader.huntScriptId = 0;
	}

	// ROUND2 E: roster recruited once before the election (shared helper) — the per-script retry
	// was vestigial. Supports are every roster member except the elected leader, which includes
	// the initiator when it lost the election.
	const uint32_t edGuid = (roster.ed != leader.guid) ? roster.ed : 0;
	const uint32_t msGuid = (roster.ms != leader.guid) ? roster.ms : 0;
	const uint32_t rpGuid = (roster.rp != leader.guid) ? roster.rp : 0;
	const uint32_t mkGuid = (roster.mk != leader.guid) ? roster.mk : 0; // #197: twin of the live slot
	// #239: twin of the live path — tolerance scales with the supports the leader actually brings.
	const uint32_t supportN = (edGuid ? 1u : 0u) + (msGuid ? 1u : 0u) + (rpGuid ? 1u : 0u) + (mkGuid ? 1u : 0u);
	const PartyLevelTolerance tol = partyLevelToleranceScaled(getBaseVocation(leader.vocationId), supportN,
		livenessCfg_.partyMonkEnable);
	// #508: the team gate's member count and weakest member level (shared helper, same in both twins).
	PartyTeamGate teamGate = partyTeamGateFor(leaderLevel, { edGuid, msGuid, rpGuid, mkGuid });

	// Find eligible scripts — same filters and per-leader tolerance as the live path.
	std::vector<const HuntScript*> eligible;
	// #406: twin of the live path -- every roster vocation must fit the script's vocation_mask.
	const uint32_t rosterVocBits = partyRosterVocBits(leader, roster.ek, roster.ed, roster.ms, roster.rp, roster.mk);
	uint32_t vocMaskRej = 0;
	if (forceScriptId == 0) s_vocMask60s.partyPicks++;
	for (const auto& script : huntScripts_) {
		if (forceScriptId > 0) {
			if (static_cast<int32_t>(script.id) != forceScriptId) continue;
		} else {
			if (!script.enabled) continue;
			if (script.patrolWaypoints.empty()) continue;
			// Hunts only — the same filter tryStartPartyHunt has (bot_party.cpp). This loop is
			// otherwise a verbatim copy of the live one, and it was the ONLY copy that never got
			// the filter: a party EK could still be handed a quest walkthrough, run it on the
			// uncapped PARTY_HUNT_TIME clock below, and "finish" it after a single truncated pass.
			// Since the virtual sim is the dominant path for hibernated bots, the live-side fix
			// was largely inert in production without this.
			if (script.scriptCategory != "hunt") continue;
			if (!scriptVocFitsParty(script, rosterVocBits)) { vocMaskRej++; continue; } // #406
			// ROUND2 E: same per-leader-vocation tolerance as the live path (shared helper, tol above).
			int32_t effectiveLevel = leaderLevel * tol.num / tol.den;
			if (script.levelMin > 0 && effectiveLevel < static_cast<int32_t>(script.levelMin)) continue;
			if (script.levelMax > 0 && leaderLevel > static_cast<int32_t>(script.levelMax)) continue;
			if (activeHunts_.count(script.id)) continue;
			if (!script.spawnGroup.empty() && activeSpawnGroups_.count(script.spawnGroup)) continue;
			if (isScriptPlayerClaimed(script.id, script.spawnGroup)) continue; // player spawn-claim
			if (isScriptHuntRepelled(script)) continue; // hunt-flagged player nearby
			if (!partyTeamGateAllows(script, teamGate)) continue; // #508: tolerance-only script, team too weak
			if (seasonHuntClosed(script)) continue; // #67: its MWC portal is not open today
		}
		eligible.push_back(&script);
	}
	if (forceScriptId <= 0) partyTeamGateLog(teamGate, leader, leaderLevel, "virtual", eligible.size());

	if (eligible.empty()) {
		botlog::debug("[BotEngine] PARTYHUNT-VFAIL: '{}' no eligible scripts (vocMask={} vocBits={})", leader.name,
			vocMaskRej, rosterVocBits);
		return false;
	}

	auto rng = std::mt19937(std::random_device{}());
	std::shuffle(eligible.begin(), eligible.end(), rng);
	if (forceScriptId == 0) dangerPreferForParty(eligible, "virtual");   // #96 party conversion

	size_t bestEdCount = rosterBestEd, bestMsCount = rosterBestMs, bestRpCount = rosterBestRp;

	for (const auto* script : eligible) {

		// Form party — purely in static maps + BotState, no engine ops.
		uint32_t partyHuntId = s_nextPartyHuntId++;

		// Reserve hunt script
		activeHunts_[script->id] = leader.guid;
		if (script->levelMin > 0 && teamGate.weakest < static_cast<int32_t>(script->levelMin)) {
			// #508 acceptance: a party placed on a script it reaches only through the tolerance.
			s_partyGate60s.teamOk++;
			s_partyGateTeamOkTotal++;
			botlog::debug("[PARTY_GATE] team-ok site=virtual leader='{}' lvl={} script={} min={} members={} weakest={} threshold={}{}",
				leader.name, leaderLevel, script->id, script->levelMin, teamGate.members, teamGate.weakest,
				(static_cast<int32_t>(script->levelMin) * livenessCfg_.partyTeamMinLevelPct + 99) / 100,
				forceScriptId > 0 ? " forced=1" : "");
		}
		if (!script->spawnGroup.empty()) {
			activeSpawnGroups_[script->spawnGroup] = leader.guid;
		}

		// Setup EK (virtual leader) — virtualAdvanceHunting drives him through phases
		botClearStaleRecovery(leader, "virtual_leader"); // #490
		leader.huntScriptId = script->id;
		leader.huntTownId = script->townId;
		leader.huntStartTime = OTSYS_TIME();
		leader.huntEndTime = leader.huntStartTime + uniform_random(PARTY_HUNT_TIME_MIN, PARTY_HUNT_TIME_MAX) * 1000LL;
		leader.huntKillCount = 0;
		leader.huntWaypointIdx = 0;
		leader.huntPatrolCycles = 0;
		leader.huntTargetId = 0;
		leader.huntChaseFailCount = 0;
		leader.huntIgnoredMonsters.clear();
		leader.huntWaypointSkipCount = 0;
		leader.huntPhase = HuntPhase::PREPARING;
		leader.state = BotAIState::HUNTING;
		leader.prepareStartTime = OTSYS_TIME();
		leader.prepareStep = 0;
		leader.prepareWaitUntil = OTSYS_TIME() + uniform_random(30, 90) * 1000LL;
		leader.prepareHasTarget = false;
		leader.partyHuntId = partyHuntId;
		leader.partyRole = PARTY_ROLE_TANK;
		leader.partyLeaderGuid = leader.guid;
		leader.isPartyHuntLeader = true;

		// Register in static maps
		s_partyHuntLeaderGuid[partyHuntId] = leader.guid;
		s_partyHuntScript[partyHuntId] = script->id;
		s_partyHuntDeathCount[partyHuntId] = 0;
		s_partyHuntKillCount[partyHuntId] = 0;
		s_botToPartyHunt[leader.guid] = partyHuntId;

		std::vector<uint32_t> members;
		members.push_back(leader.guid);

		// Setup virtual supports — pinned to leader by virtualAdvancePartyHunt.
		auto setupVirtualSupport = [&](uint32_t guid, uint8_t role) {
			auto it = guidToIndex_.find(guid);
			if (it == guidToIndex_.end()) return;
			auto& supportBot = bots_[it->second];

			s_partyWasInactive[guid] = !supportBot.active;

			botClearStaleRecovery(supportBot, "virtual_support"); // #490
			// Release any virtualSim hunt the support was running
			if (supportBot.huntScriptId > 0) {
				activeHunts_.erase(supportBot.huntScriptId);
				for (const auto& hs : huntScripts_) {
					if (hs.id == supportBot.huntScriptId && !hs.spawnGroup.empty()) {
						activeSpawnGroups_.erase(hs.spawnGroup);
						break;
					}
				}
				supportBot.huntScriptId = 0;
			}
			// The virtual twin of the normalisation in formPartyWithLeader's setupSupport. This
			// path is the DOMINANT one — most parties form while every member is hibernated — so a
			// fix applied only to the live handler would have been largely inert in production.
			supportBot.huntPhase = HuntPhase::PREPARING;
			supportBot.huntWaypointIdx = 0;
			supportBot.huntWaypointSkipCount = 0;
			supportBot.huntKillCount = 0;
			supportBot.huntIgnoredMonsters.clear();

			// Defensive: a candidate that began an AdvStone trip in the selection→setup gap
			// would keep running doAdventurerStone (preempts the state switch) and never
			// follow. findBotsForParty already excludes advStoneActive; this closes the race.
			clearAdvStoneState(supportBot);
			clearFishingRun(supportBot.guid); // closes the same selection->setup race
			endHouseVisit(supportBot.guid, "party_conscripted"); // same race, same reason
			endShrineVisit(supportBot.guid, "party_conscripted"); // a carried visit (hibernateShrineVisit)

			supportBot.state = BotAIState::PARTY;
			supportBot.partyHuntId = partyHuntId;
			supportBot.partyRole = role;
			supportBot.partyLeaderGuid = leader.guid;
			supportBot.isPartyHuntLeader = false;
			supportBot.huntTargetId = 0;
			supportBot.hasWalkTarget = false;
			supportBot.followingCityRoute = false;
			supportBot.cityRouteWps.clear();
			supportBot.cityRouteIdx = 0;
			s_botToPartyHunt[guid] = partyHuntId;
			members.push_back(guid);
		};

		if (edGuid) setupVirtualSupport(edGuid, PARTY_ROLE_HEALER);
		if (msGuid) setupVirtualSupport(msGuid, PARTY_ROLE_DPS_MAGE);
		if (rpGuid) setupVirtualSupport(rpGuid, PARTY_ROLE_DPS_RANGED);
		if (mkGuid) setupVirtualSupport(mkGuid, PARTY_ROLE_MONK); // #197

		s_partyHuntMembers[partyHuntId] = members;

		// #240: the live twin (formPartyWithLeader) travels to a hunt in another town before it
		// prepares; this one prepared wherever the leader stood and then "walked" the other town's
		// travel_to by index. Harmless while hibernated, but a team WOKEN in PREPARING ran its
		// depot/shop in the wrong town and then followed a travel_to starting 1,000+ tiles away:
		// followWaypoints' 200-tile sanity guard aborted it ("travel route aborted"), the leader
		// teleported home and the party disbanded with 0 kills -- 37 of 81 PREPARING wakes
		// (2026-11-23..25), every one of them a cross-town script. Travel first, exactly like live;
		// the supports mirror the leader's position while it rides (virtualAdvancePartyHunt).
		// Only from a town with a boat/carpet: without one startTravel falls back to
		// findNearestRecoveryRoute, which would swap the party script for a recovery script on a
		// hibernated leader. Such a leader keeps the old behaviour; the live redirect in
		// doHuntPrepare (redirectHuntToScriptTown) still sends it on its way if it is woken.
		const bool crossTown = script->townId != leader.townId
			&& huntTownTravelPossible(leader.townId, *script);
		const uint32_t fromTown = leader.townId;
		if (crossTown) {
			leader.pendingHuntAfterTravel = true;
			startTravel(leader, script->townId);
		}

		std::string memberNames;
		for (uint32_t guid : members) {
			auto mIt = guidToIndex_.find(guid);
			if (mIt == guidToIndex_.end()) continue;
			const auto& mBot = bots_[mIt->second];
			if (!memberNames.empty()) memberNames += ", ";
			memberNames += mBot.name;
			memberNames += "(";
			// Label by VOCATION, as the live path does (a non-EK leader used to print "EK").
			memberNames += vocShortName(getBaseVocation(mBot.vocationId));
			if (mBot.partyRole == PARTY_ROLE_TANK) memberNames += "*"; // * = leader
			memberNames += ")";
		}

		botlog::debug("[BotEngine] PARTY_HUNT #{} virtual-formed: '{}' [{}] — {} virtual members: {} (leader='{}' voc={} elected={}, initiator guid={}, target={} tol={}/{})",
			partyHuntId, script->name, script->id, members.size(), memberNames,
			leader.name, getBaseVocation(leader.vocationId),
			leader.guid == initiatorGuid ? "INITIATOR" : vocShortName(getBaseVocation(leader.vocationId)),
			initiatorGuid, roster.target, tol.num, tol.den);
		if (crossTown) {
			botlog::debug("[HUNT_TOWN_TRAVEL] site=virtual_form bot='{}' party=#{} script={} from_town={} to_town={} state={}",
				leader.name, partyHuntId, script->id, fromTown, script->townId, botStateName(leader.state));
		}

		return true;
	}

	botlog::debug("[BotEngine] PARTYHUNT-VFAIL: '{}' lv{} no supports across {} scripts (best ed={}, ms={}, rp={})",
		leader.name, leaderLevel, eligible.size(), bestEdCount, bestMsCount, bestRpCount);
	return false;
}

// Dissolve a virtual party — clears all static maps + BotState party fields without
// touching Canary engine ops (no exitPartyMode, no Party::disband). Used when the
// virtual leader transitions to LEAVING/RESUPPLYING.
void BotEngine::dissolveVirtualPartyHunt(uint32_t partyHuntId, const std::string& reason) {
	partyReturnLogDisband(partyHuntId, reason, true); // #193: closes the team-return record, if any
	auto membersIt = s_partyHuntMembers.find(partyHuntId);
	if (membersIt == s_partyHuntMembers.end()) return;

	auto members = membersIt->second; // copy — we'll modify the map
	botlog::debug("[BotEngine] PARTY_HUNT #{} virtual-dissolved: {}", partyHuntId, reason);

	auto leaderIt = s_partyHuntLeaderGuid.find(partyHuntId);
	uint32_t leaderGuid = (leaderIt != s_partyHuntLeaderGuid.end()) ? leaderIt->second : 0;

	for (uint32_t guid : members) {
		// BOT_PARTY_CAP (ratchet insurance): unconditional erase BEFORE the guidToIndex_ guard —
		// s_botToPartyHunt.size() is the cap numerator, so a stranded entry would permanently
		// consume cap headroom. No-op when already absent; the erase below stays harmlessly.
		s_botToPartyHunt.erase(guid);
		auto it = guidToIndex_.find(guid);
		if (it == guidToIndex_.end()) continue;
		auto& mBot = bots_[it->second];

		mBot.partyHuntId = 0;
		mBot.partyRole = 0;
		mBot.partyLeaderGuid = 0;
		mBot.isPartyHuntLeader = false;
		s_botToPartyHunt.erase(guid);
		s_partyLeaderId.erase(guid); // BOT_PARTY_LEAK_FIX: was never erased here — a stale entry
		                             // hid genuine leaks from any s_partyLeaderId-based check
		s_followerLastLeaderZ.erase(guid);
		s_followerZChangeDetected.erase(guid);
		s_followerSeparatedSince.erase(guid);
		s_partyFollowTeleportCooldown.erase(guid);
		s_followerLastTeleLeaderZ.erase(guid);
		s_followerLeaderZStamp.erase(guid);
		s_partyFormationOffset.erase(guid); // P8 inc2
		s_lastSlotRollMs.erase(guid);
		s_partyLeaderHibHold.erase(guid); // #263

		// Supports go back to IDLE (re-roll naturally). Leader keeps huntScriptId so
		// virtualAdvanceHunting can continue him through LEAVING/RESUPPLYING solo.
		if (guid != leaderGuid) {
			mBot.state = BotAIState::IDLE;
			mBot.nextRerollTime = OTSYS_TIME() + uniform_random(5, 30) * 1000;
			// #250: a support mirrors the leader, so after party_return_depot it is at the depot; on
			// every other virtual dissolve (safety timeout, quest clock, spawn claim, travel timeout)
			// it was left IDLE inside the spawn. Live twin: dissolvePartyHunt / exitPartyHuntMode.
			sendExPartyMemberHome(mBot, partyHuntId, reason.c_str());
		}
	}

	s_partyHuntMembers.erase(partyHuntId);
	s_partyHuntScript.erase(partyHuntId);
	s_partyHuntLeaderGuid.erase(partyHuntId);
	s_partyHuntDeathCount.erase(partyHuntId);
	s_partyHuntKillCount.erase(partyHuntId);
}

// Called from wakeBot's cascade after all party members are live. Builds the Canary
// Party retroactively so the team is visible/functional in the game world.
void BotEngine::materializeCanaryParty(uint32_t partyHuntId) {
	auto leaderIt = s_partyHuntLeaderGuid.find(partyHuntId);
	if (leaderIt == s_partyHuntLeaderGuid.end()) return;
	uint32_t leaderGuid = leaderIt->second;

	auto lIt = guidToIndex_.find(leaderGuid);
	if (lIt == guidToIndex_.end()) return;
	auto& leaderBot = bots_[lIt->second];
	auto leaderPlayer = leaderBot.getPlayer();
	if (!leaderPlayer) {
		botlog::debug("[BotEngine] materializeCanaryParty #{}: leader has no Player", partyHuntId);
		return;
	}

	// If a Party already exists AND we lead it (live formation path already built one), skip.
	// BOT_PARTY_LEAK_FIX: a woken leader carrying a STALE party used to make this return silently,
	// so the hunt ran with a phantom party and the supports never joined.
	if (auto existing = leaderPlayer->getParty()) {
		if (existing->getLeader() == leaderPlayer) return;
		reclaimStaleCanaryParty(leaderGuid, "materialize_stale");
		if (leaderPlayer->getParty()) return; // could not reclaim — do not build a second party
	}

	auto party = Party::create(leaderPlayer);
	if (!party) {
		botlog::debug("[BotEngine] materializeCanaryParty #{}: Party::create returned null", partyHuntId);
		return;
	}

	auto membersIt = s_partyHuntMembers.find(partyHuntId);
	if (membersIt == s_partyHuntMembers.end()) return;

	// FC-safe placement: route support teleports through chooseWakePosition so none land on
	// the leader's ladder/hole/teleport tile or stack on the leader's exact tile (the Cormaya
	// bug). materializeCanaryParty runs inside the wakeBot cascade, whose per-member wakes
	// already populated burstReservedTiles_ via chooseWakePosition — reuse it; self-heal only
	// for a cold caller where every member was already awake (no per-member wake fired).
	if (burstReservedTiles_.empty()) beginWakeBurst();
	// Reserve the leader's own tile so a support never displaces onto it / its descent tile.
	burstReservedTiles_.insert(packPosU64(leaderBot.currentPos));

	const Position leaderPos = leaderPlayer->getPosition();
	uint32_t joined = 0, kept = 0, moved = 0;
	for (uint32_t guid : membersIt->second) {
		if (guid == leaderGuid) continue;
		auto mIt = guidToIndex_.find(guid);
		if (mIt == guidToIndex_.end()) continue;
		auto& supportBot = bots_[mIt->second];
		auto supportPlayer = supportBot.getPlayer();
		if (!supportPlayer) continue;

		// #217: the per-member wake just placed this support at its own virtual position, which the
		// virtual sim keeps next to the leader. Leave it there when it is on the leader's floor and
		// on his screen. This used to re-place every support through chooseWakePosition(leaderPos):
		// the leader's own tile is occupied (isUnsafeWakeTile's queryAdd refuses it), a PARTY-state
		// bot has no route to rewind, so it fell back to the TEMPLE -- on every cast-wake the team
		// appeared in a temple/depot and was rescue-teleported to the hunt 2-3 s later.
		// Otherwise (a cold caller, or a support whose own wake landed elsewhere): near the leader
		// via chooseSafePartyFollowPos, which never sends a follower to temple.
		const Position from = supportPlayer->getPosition();
		const int32_t cheb = std::max(std::abs(static_cast<int32_t>(from.x) - static_cast<int32_t>(leaderPos.x)),
			std::abs(static_cast<int32_t>(from.y) - static_cast<int32_t>(leaderPos.y)));
		const bool keep = from.z == leaderPos.z && cheb <= MAP_MAX_CLIENT_VIEW_PORT_X;
		Position placeAt = from;
		if (keep) {
			kept++;
		} else {
			placeAt = choosePartyPlacement(supportBot, leaderPos, burstReservedTiles_, "materialize", false);
			if (placeAt.x != 0 && placeAt != from) { // #277: no position = it stays; the follow net moves it
				BOT_TELEPORT(supportPlayer, placeAt, true);
			}
			placeAt = supportPlayer->getPosition();
			moved++;
		}
		botlog::debug("[PARTY_MAT] party=#{} support='{}' how={} from=({},{},{}) to=({},{},{}) leader=({},{},{}) cheb={}",
			partyHuntId, supportBot.name, keep ? "kept" : "near_leader", from.x, from.y, from.z,
			placeAt.x, placeAt.y, placeAt.z, leaderPos.x, leaderPos.y, leaderPos.z, cheb);
		supportBot.currentPos = placeAt;
		supportBot.lastPos = placeAt;
		supportPlayer->setSecureMode(true);

		party->invitePlayer(supportPlayer);
		party->joinParty(supportPlayer);
		joined++;
	}

	party->setSharedExperience(leaderPlayer, true);
	botlog::debug("[BotEngine] PARTY_HUNT #{} materialized: leader='{}' joined={} supports (kept={} moved={})",
		partyHuntId, leaderPlayer->getName(), joined, kept, moved);

	// #240 closed-loop signal: the phase a party was woken in, and whether its leader stands in the
	// hunt's town. Join with the party's `dissolving: <reason> (... kills=N)` line by #id to get the
	// "woken in PREPARING -> party_return_depot kills=0" rate (39/326 before the fix).
	{
		uint32_t scriptTown = 0;
		if (auto sIt = s_partyHuntScript.find(partyHuntId); sIt != s_partyHuntScript.end()) {
			for (const auto& s : huntScripts_) {
				if (s.id == sIt->second) { scriptTown = s.townId; break; }
			}
		}
		botlog::debug("[PARTY_WAKE] party=#{} leader='{}' state={} phase={} prepStep={} script={} scriptTown={} leaderTown={} cross={} travelTo={} at=({},{},{})",
			partyHuntId, leaderBot.name, botStateName(leaderBot.state), static_cast<int>(leaderBot.huntPhase),
			leaderBot.prepareStep, leaderBot.huntScriptId, scriptTown, leaderBot.townId,
			scriptTown != 0 && scriptTown != leaderBot.townId ? 1 : 0, leaderBot.travelDestTownId,
			leaderPos.x, leaderPos.y, leaderPos.z);
	}
}

void BotEngine::forceDeactivateBot(uint32_t guid) {
	auto it = guidToIndex_.find(guid);
	if (it == guidToIndex_.end()) return;
	audClearFirstActPending(guid); // #125 review

	auto& bot = bots_[it->second];

	// Adv Stone trip / training cleanup before we tear down the player. setTraining(false)
	// stops the Lua exercise-training addEvent loop from outliving the player reference.
	if (bot.advStoneActive) {
		endAdventurerStoneTrip(bot);
	} else {
		// Defensive: training flag without active trip (shouldn't happen, but cheap insurance).
		stopAdvStoneTrainingIfActive(bot);
	}
	// Same for house dummy training, which starts the SAME Lua loop against a house's dummy.
	// clearFishingRun is deliberately NOT wired into this teardown and does not need to be —
	// fishing has no Lua-side loop to outlive it — which is exactly why "wire it wherever
	// clearFishingRun is wired" would have missed the one path that matters here.
	stopHouseTrainingIfActive(bot);
	endTradeForBot(bot, "force_deactivate"); // #69: close the window, minted coins back to the bank
	endHouseVisit(guid, "force_deactivate");
	endShrineVisit(guid, "force_deactivate");
	dropPendingRescue(guid, "force_deactivate");
	bedSleepers_.erase(guid);  // the bed keeps the sleeper; activation gets it up (#27)

	auto& db = Database::getInstance();

	// If bot has a hunt reservation, save its state to DB so it can resume on reactivation.
	// Do NOT erase the reservation from activeHunts_ — keep the spawn locked for this bot.
	if (bot.huntScriptId > 0) {
		saveSingleBotState(bot);
		// Keep activeHunts_[huntScriptId] = guid — spawn stays reserved
		// huntScriptId kept in BotState for reservation tracking
	} else {
		// No hunt reservation — nothing to save or preserve
	}

	// Cleanup stuck-loop counters
	s_fcConsecutiveFailures.erase(guid);
	s_lastRouteSource.erase(guid);
	s_lastHeartbeat.erase(guid);
	s_depotLockerRerollTime.erase(guid);
	s_depotDwellWalkTarget.erase(guid);
	s_depotDwellWalkFails.erase(guid);
	s_lastFcPositions.erase(guid);
	s_leavingPhaseStart.erase(guid);
	s_leavingWpTimer.erase(guid);
	s_leavingCombat.erase(guid); // #413
	s_huntTravelStart.erase(guid);
	s_walkTargetTimer.erase(guid);
	s_travelFcRecoveryCount.erase(guid);
	s_travelStartTime.erase(guid);
	s_travelDestPOI.erase(guid);
	s_travelArriveTarget.erase(guid);
	s_travelSrcPOI.erase(guid);
	s_travelTalkStep.erase(guid);
	s_fightJourney.erase(guid);  // #301
	s_travelAfterRecovery.erase(guid); s_travelStallSince.erase(guid); s_travelStallFires.erase(guid); // #54
	s_journeyPzHold.erase(guid); // #301
	s_roshTrip.erase(guid); // #291 (s_roshArriveMode is kept: it is where the bot is, not what it does)
	s_lastRouteEndPos.erase(guid);
	walkPauseInfo_.erase(guid);
	s_walkObsPending.erase(guid); // #120
	clearWalkDesync(guid);        // #144
	botMoveForget(guid);          // #198
	s_walkObsNextCheckMs.erase(guid);
	s_zPlanWait.erase(guid); // #116
	clearDepotBlacklist(guid);

	// Cleanup party hunt state if bot was in autonomous party hunt
	if (bot.partyHuntId > 0) {
		if (bot.isPartyHuntLeader) {
			dissolvePartyHunt(bot.partyHuntId, "force_deactivate");
		} else {
			exitPartyHuntMode(bot, /*sendHome=*/false, "force_deactivate"); // being removed: no rescue teleport to queue
		}
	}

	// Cleanup party state if bot was in party (human-led)
	if (bot.state == BotAIState::PARTY) {
		auto player = bot.getPlayer();
		if (player) {
			auto party = player->getParty();
			if (party) {
				party->leaveParty(player, true);
			}
		}
		s_partyLeaderId.erase(guid);
		s_lastLeaderPos.erase(guid);
		s_lastPartyHealTime.erase(guid);
		s_partyWasInactive.erase(guid);
		s_partyPrevSecureMode.erase(guid);
	}

	// BOT_PARTY_LEAK_FIX: the block above is keyed on state==PARTY (and the one before it on
	// partyHuntId), so a bot holding a STALE Canary party — engine state already zero — matched
	// neither and had its Player destroyed with the party still attached. If it was the Canary
	// leader that party becomes unreclaimable by any stock call. Last exit, covers both.
	endSpar(guid, "deactivate"); // #87
	reclaimStaleCanaryParty(guid, "forceDeactivateBot");

	// True offline: remove bot from game world
	auto player = bot.getPlayer();
	if (player) {
		// Save current position to players table before removing
		auto pos = player->getPosition();
		g_botDatabaseTasks().execute(fmt::format(
			"UPDATE `players` SET `posx`={}, `posy`={}, `posz`={} WHERE `id`={}{}",
			pos.x, pos.y, pos.z, guid, botcompat::worldFilter()));
		player->loginPosition = pos; // #423: the save below writes the same position
		saveBotPlayerOnLeave(bot, player, false, "force_deactivate"); // #423

		player->setCastBroadcasting(false);
		// JITTER FIX: async DELETE (was sync executeQuery — see hibernateBot fix).
		g_botDatabaseTasks().execute(fmt::format("DELETE FROM `cast_broadcasters` WHERE `player_id` = {}", guid));
		g_game().removeCreature(player, false);
		g_game().removePlayer(player);
		player->setOnline(false);
		botGuildOnlineSync(player, "force_deactivate"); // #435
		bot.playerRef = std::weak_ptr<Player>();
	}

	// Drop any hibernation-pool ref so the Player destructor fires on shutdown
	// (deactivateAll calls this for every active bot, including hibernated ones since
	// they have active=true). Without this, pool keeps Players alive past shutdown.
	auto poolIt = hibernationPool_.find(guid);
	if (poolIt != hibernationPool_.end()) {
		auto poolPlayer = poolIt->second;
		hibernationPool_.erase(poolIt);
		if (poolPlayer) {
			poolPlayer->setOnline(false);
			// Save position for next-boot DB load (pool is in-memory only, lost on restart).
			// #270: the VIRTUAL position, as deactivateBot does. The pooled Player still holds the
			// tile it hibernated on, so this wrote a position from before the whole virtual trip,
			// next to a saved state (TRAVELING, a hunt phase) that the trip had moved on from.
			auto pos = bot.currentPos.x > 0 ? bot.currentPos : poolPlayer->getPosition();
			poolPlayer->loginPosition = pos; // #284: a save still queued must not write the hibernation tile after this
			g_botDatabaseTasks().execute(fmt::format(
				"UPDATE `players` SET `posx`={}, `posy`={}, `posz`={} WHERE `id`={}{}",
				pos.x, pos.y, pos.z, guid, botcompat::worldFilter()));
			saveBotPlayerOnLeave(bot, poolPlayer, true, "force_deactivate"); // #423
			g_game().setPlayerAway(poolPlayer, false); // now VIP lists see it log out
		}
	}
	setBotHibernated(bot, false);

	bot.active = false;
	bot.state = BotAIState::INACTIVE;
	bot.townId = 0;
	bot.townName.clear();
	// Note: huntScriptId is intentionally NOT cleared if a hunt reservation was saved
	// It stays set so the reservation in activeHunts_ remains associated with this bot
	bot.lastDeathTime = OTSYS_TIME();
	bot.deathPauseUntil = 0;
	bot.recoveryWaypoints.clear();
	bot.isRecoveryRoute = false;
	s_targetHpTracker.erase(guid);
	s_lastTrackedTargetId.erase(guid);
	s_lastZChangeTime.erase(guid);
	s_zChangeLatch.erase(guid); // #386
	s_lastMoveTime.erase(guid);
	s_lastZPursuitTime.erase(guid);
	s_targetLastSameZPos.erase(guid);
	s_lastAttackerSeenTime.erase(guid);
	s_combatNoTargetSince.erase(guid);
	s_targetTrail.erase(guid);
	s_inRangeSince.erase(guid);
	s_inRangeAttackSnapshot.erase(guid);
	s_retreatUntil.erase(guid);
	s_lastFoughtCreature.erase(guid);
	s_lastCombatExitTime.erase(guid);
	s_returnPos.erase(guid);
	s_returnStartTime.erase(guid);
	s_reengageTarget.erase(guid);
	s_reengageUntil.erase(guid);
	s_pvpDanceCd.erase(guid);
	s_pvpHasteCd.erase(guid);
	s_pvpWallCd.erase(guid);
	s_pvpPendingWall.erase(guid);
	leaveGang(guid); // Feature 1: release gang membership + skull reservation
}

void BotEngine::forceDeactivateBotForReload(uint32_t guid) {
	audClearFirstActPending(guid); // #125 review
	auto it = guidToIndex_.find(guid);
	if (it == guidToIndex_.end()) return;

	auto& bot = bots_[it->second];

	// Adv Stone trip cleanup before hot-reload tears down the engine. Critical: the Lua
	// `exerciseTrainingEvent` addEvent loop lives in main-binary Lua state and survives
	// dlclose/dlopen — without setTraining(false) here, the loop would run forever after
	// reload, hitting the dummy from wherever the bot ended up.
	if (bot.advStoneActive) {
		endAdventurerStoneTrip(bot);
	} else {
		stopAdvStoneTrainingIfActive(bot);
	}
	// House dummy training starts that same main-binary Lua loop, so it needs the same treatment
	// on the reload path. The visit itself is ended too: the run lives in a .so-local map that
	// dlclose destroys, so leaving it would strand the tile/dummy/occupancy claims for a run
	// nothing can finish.
	stopHouseTrainingIfActive(bot);
	endHouseVisit(guid, "reload");
	endShrineVisit(guid, "reload");
	dropPendingRescue(guid, "reload");

	// Release hunt reservation if hunting
	if (bot.huntScriptId > 0) {
		activeHunts_.erase(bot.huntScriptId);
		for (auto& hs : huntScripts_) {
			if (hs.id == bot.huntScriptId && !hs.spawnGroup.empty()) {
				activeSpawnGroups_.erase(hs.spawnGroup);
				break;
			}
		}
	}

	// BOT_PARTY_INVITE_RENDEZVOUS trap #11 — a HUMAN-led party member must leave its Canary party
	// HERE, while its Player is still in the world and leaveParty can do its job. All the engine
	// bookkeeping (s_partyLeaderId, s_rvMember, the assembly record) lives in .so-local statics
	// that dlclose destroys, so after reload nothing would remember the membership — but Party
	// itself lives in the main binary and would keep the bot in the human's memberList forever.
	// reclaimStaleCanaryParty cannot help: it refuses any party containing a real player, which
	// is exactly this case. Pre-existing for today's /party bots; walk-in makes it routine.
	if (s_partyLeaderId.count(guid) > 0 && s_botToPartyHunt.count(guid) == 0) {
		if (auto partyPlayer = bot.getPlayer()) {
			if (auto party = partyPlayer->getParty()) {
				party->leaveParty(partyPlayer, true);
				botlog::debug("[BotEngine] reload drain: '{}' left its human-led party", bot.name);
			}
			// Pending invitation too — the same isLogout=false hole as hibernate/deactivate.
			partyPlayer->clearPartyInvitations();
		}
	}
	s_partyLeaderId.erase(guid);
	s_pendingInvites.erase(guid);
	s_inviteDebugKeepAlive.erase(guid);
	dropAssemblyMember(guid, "reload");

	// NOTE: Do NOT touch cast broadcasting or teleport — bot stays in place
	// Cast viewers remain connected through the .so reload

	bot.active = false;
	bot.state = BotAIState::INACTIVE;
	bot.townId = 0;
	bot.townName.clear();
	bot.huntScriptId = 0;
	bot.recoveryWaypoints.clear();
	bot.isRecoveryRoute = false;
	leaveGang(guid); // Feature 1: drop gang membership before reload (statics reset anyway)
}

void BotEngine::pauseBotForDeath(uint32_t guid) {
	auto it = guidToIndex_.find(guid);
	if (it == guidToIndex_.end()) return;

	auto& bot = bots_[it->second];
	efficiencyNote(bot, EfficiencyNote::DEATH); // While it still belongs to its event, raid or hunt
	// A seasonal event run ends with the death (the bot respawns at its temple, far from the site).
	// Before preDeathState is saved, so the resume does not restore an event leg's HUNTING state.
	if (!eventRuns_.empty() && isEventRunning(guid)) endEventRun(bot, "death", true);
	raidNoteDeath(bot); // Out of the raid, for the same reason

	// Save current state so we can resume after the pause
	bot.preDeathState = bot.state;
	// 1 second offline pause (server processes death: despawn, condition cleanup, skull clearing)
	bot.deathPauseUntil = OTSYS_TIME() + 1000;
	bot.lastDeathTime = OTSYS_TIME();
	// #96: record the death zone NOW — onDeath runs before Player::death() teleports the bot, so
	// the position is still the death tile and the hunt reservation is intact.
	dangerNoteDeath(bot, bot.getPlayer());

	// Clear combat/target state but preserve hunt/travel state
	auto player = bot.getPlayer();
	// #99: who was killing us, and where — read before the target fields are cleared below.
	recordBotDeath(bot, player);
	fightProgressReset(guid);
	s_exivaChase.erase(guid);
	// #87: a spar never kills, but anything else might; the pair (and its party) ends here.
	endSpar(guid, "death");
	if (player) {
		player->setAttackedCreature(nullptr);
		// Keep a strong reference to prevent Player destruction after despawn()
		dyingBots_[guid] = player;
	}
	bot.attackerId = 0;
	bot.pkTarget = 0;
	bot.huntTargetId = 0;
	bot.huntChaseFailCount = 0;

	// Adventurer's Stone trip cleanup: bot dying mid-trip would otherwise keep
	// advStoneActive=true after respawn, and doAdventurerStone() would try to drive
	// a freshly-respawned bot back through the dungeon. Abort cleanly instead.
	if (bot.advStoneActive) {
		castLog(bot, "DEATH: aborting Adventurer's Stone trip");
		endAdventurerStoneTrip(bot);
	}

	// Clear stale return walk state — bot will respawn at temple, not pre-combat position
	// A bot that dies mid-visit respawns at the temple and would otherwise resume walking to the
	// same NPC across town, still holding a claim on that approach tile. Drop the walk and the
	// claim together.
	bot.hasWalkTarget = false;
	bot.currentPOI = nullptr;
	clearPlannerWalk(guid);
	clearFishingRun(guid);
	clearIdleDefense(bot, "death"); // #171
	endHouseVisit(guid, "deactivate");
	endShrineVisit(guid, "deactivate");
	s_returnPos.erase(guid);
	s_returnStartTime.erase(guid);
	s_retreatUntil.erase(guid);
	s_pvpDanceCd.erase(guid);
	s_pvpHasteCd.erase(guid);
	s_pvpWallCd.erase(guid);
	s_pvpPendingWall.erase(guid);
	s_gangVictimLastDist.erase(guid);
	s_gangFleeStreak.erase(guid);
	s_gangBoxRollNext.erase(guid);
	s_gangVictimLastPos.erase(guid);
	// TRAIL: a dead follower's cursor/session must not survive into the respawn (per-follower
	// state; the shared leader-keyed trail lives on for the surviving siblings).
	s_followerCursor.erase(guid);
	s_followerZHopSession.erase(guid);
	leaveGang(guid); // Feature 1: release gang membership + skull reservation on death

	// Party hunt death handling
	if (bot.partyHuntId > 0) {
		auto dcIt = s_partyHuntDeathCount.find(bot.partyHuntId);
		if (dcIt != s_partyHuntDeathCount.end()) {
			dcIt->second++;
		}

		if (bot.isPartyHuntLeader) {
			// EK leader died → dissolve the entire party hunt
			castLog(bot, "DEATH: Party hunt EK leader died, dissolving party");
			dissolvePartyHunt(bot.partyHuntId, "leader_death");
		} else {
			// Support bot died → keep partyHuntId so we can re-join after respawn
			castLog(bot, fmt::format("DEATH: Party hunt support bot died (partyHuntId={}), will re-join after respawn",
				bot.partyHuntId));
		}
	}

	castLog(bot, fmt::format("DEATH: Server handling death, will re-login in 1s then chill at temple, resume state {}",
		botStateName(bot.preDeathState)));
}

// #384 twin of the live chill end (tickBot, "Phase 2 expired"). A bot can hibernate during its temple
// chill (hibernateBot only refuses Phase 1, dyingBots_), and the virtual sim used to advance it as the
// IDLE the chill shows -- a fresh virtual hunt pick on top of the dead hunt's reservation -- until the
// wake handed it the saved state anyway. Now it holds still until the chill ends, as the live tick
// does, then resumes the saved state. The hunt itself was settled at the re-login (resumeHuntAfterDeath);
// a party support goes back to its party if it still exists (the live end teleports it to the leader;
// asleep, the party sim carries it), else it drops the party fields as the live end does.
bool BotEngine::virtualDeathChillTick(BotState& bot, int64_t now) {
	if (bot.deathPauseUntil <= 0) return false;
	if (now < bot.deathPauseUntil) return true;
	bot.deathPauseUntil = 0;
	s_deathLoopAbortPending.erase(bot.guid);
	if (bot.partyHuntId > 0 && !bot.isPartyHuntLeader) {
		if (s_partyHuntMembers.count(bot.partyHuntId) > 0 && s_partyHuntLeaderGuid.count(bot.partyHuntId) > 0) {
			bot.state = s_rvMember.count(bot.guid) > 0 ? BotAIState::IDLE : BotAIState::PARTY;
			botlog::debug("[DEATH_RESUME] bot='{}' guid={} side=virtual chill_end -> {} party={}", bot.name, bot.guid,
				botStateName(bot.state), bot.partyHuntId);
			return false;
		}
		bot.partyHuntId = 0;
		bot.partyRole = 0;
		bot.partyLeaderGuid = 0;
		s_botToPartyHunt.erase(bot.guid);
	}
	bot.state = bot.preDeathState == BotAIState::PK_ATTACK ? BotAIState::IDLE : bot.preDeathState;
	botlog::debug("[DEATH_RESUME] bot='{}' guid={} side=virtual chill_end -> {} hunt={} phase={}", bot.name, bot.guid,
		botStateName(bot.state), bot.huntScriptId, huntPhaseName(bot.huntPhase));
	return false;
}

void BotEngine::setBotAIPaused(uint32_t guid, bool paused) {
	auto it = guidToIndex_.find(guid);
	if (it == guidToIndex_.end()) return;
	bots_[it->second].aiPaused = paused;
}

void BotEngine::setAllBotsAIPaused(bool paused) {
	uint32_t affected = 0;
	for (auto& bot : bots_) {
		if (bot.active) {
			bot.aiPaused = paused;
			affected++;
		}
	}
	botlog::info("[BotEngine] setAllBotsAIPaused({}) — applied to {} active bots", paused ? "true" : "false", affected);
}

bool BotEngine::reactivateBotForReload(uint32_t guid) {
	auto it = guidToIndex_.find(guid);
	if (it == guidToIndex_.end()) return false;

	auto& bot = bots_[it->second];
	if (bot.active) return false;
	if (bot.resident) return activateResident(bot);

	auto player = bot.getPlayer();
	if (!player) return false;

	bot.active = true;
	bot.state = BotAIState::IDLE;
	bot.tickCounter = botInitialTickPhase(bot.guid);  // guid-phased (Phase 1) — not 0
	s_depotLockerRerollTime.erase(bot.guid);
	s_depotDwellWalkTarget.erase(bot.guid);
	s_depotDwellWalkFails.erase(bot.guid);
	s_routeProgress.erase(bot.guid);
	s_lastFcPositions.erase(bot.guid);
	s_walkTargetTimer.erase(bot.guid);
	s_travelFcRecoveryCount.erase(bot.guid);
	s_travelStartTime.erase(bot.guid); s_travelDestPOI.erase(bot.guid); s_travelSrcPOI.erase(bot.guid); s_lastRouteEndPos.erase(bot.guid); s_travelArriveTarget.erase(bot.guid);
	s_huntTravelStart.erase(bot.guid);
	s_fightJourney.erase(bot.guid); s_journeyPzHold.erase(bot.guid); // #301

	// Set town from player's DB assignment BEFORE teleporting
	auto town = player->getTown();
	if (town) {
		bot.townId = town->getID();
		auto nameIt = travelTownNames_.find(town->getID());
		bot.townName = (nameIt != travelTownNames_.end()) ? nameIt->second : town->getName();
	}

	// Teleport to random starting location (same logic as activateBot)
	{
		int spawnRoll = uniform_random(1, 100);
		bool spawned = false;

		auto& allPOIs = getCityPOIs();
		auto poiIt = allPOIs.find(bot.townId);
		Position depotPos;
		if (poiIt != allPOIs.end()) {
			for (const auto& poi : poiIt->second) {
				if (poi.type == POIType::DEPOT) { depotPos = poi.pos; break; }
			}
		}

		if (spawnRoll <= 40 && depotPos.x > 0) {
			// Try radius=1 first for accurate POI placement, fall back to wider radius
			// if no walkable adj tile is free (e.g. cluster of bots already at depot).
			Position tile = findRandomTileNear(depotPos, 1, 1);
			if (tile.x == 0) tile = findRandomTileNear(depotPos, 5, 1);
			if (tile.x > 0) {
				BOT_TELEPORT(player, tile, true);
				bot.currentPos = tile;
				spawned = true;
			}
		} else if (spawnRoll <= 65) {
			auto boatPos = getTravelPosition(bot.townId).first;
			if (boatPos.x > 0) {
				// Same tighten-then-fallback pattern for boat tile.
				Position tile = findRandomTileNear(boatPos, 1);
				if (tile.x == 0) tile = findRandomTileNear(boatPos, 4);
				if (tile.x > 0) {
					BOT_TELEPORT(player, tile, true);
					bot.currentPos = tile;
					spawned = true;
				}
			}
		} else if (spawnRoll <= 85) {
			teleportToTemple(bot, /*rescue=*/false);
			spawned = true;
		} else if (depotPos.x > 0) {
			// findPZBoundaryTile keeps radius=8 — its job is finding the PZ boundary
			// edge, which is typically deep into PZ. Tightening to 1 would miss it.
			Position tile = findPZBoundaryTile(depotPos, 8);
			if (tile.x > 0) {
				BOT_TELEPORT(player, tile, true);
				bot.currentPos = tile;
				spawned = true;
			}
		}

		if (!spawned) {
			teleportToTemple(bot, /*rescue=*/false);
		}
	}
	// Cast (#131). A bot that was AWAKE at reload kept its Player, so its broadcast is still on and
	// any viewer stays connected -- the re-assert below changes nothing for it (no disconnect, the
	// flag is already true). A bot that was HIBERNATED at reload is a different Player: executeReload
	// re-materialized it from the DB (Game.loadBotPlayer), or recoverOrphanForReload re-attached the
	// pooled one, and hibernateBot had switched that one off. Either way it is now awake and in the
	// cast list (getActiveBotNames), but botCameraLogin only wakes a bot it cannot find in g_game, so
	// a camera got "This player is not broadcasting" until something hibernated and woke the bot.
	// Bring it back to the state startup leaves it in, exactly as activateBot and wakeBot do.
	const bool castWasOn = enableBotCastBroadcast(guid, player);
	botGuildOnlineSync(player, "reload"); // #435: idempotent, the list survives the engine swap
	// NOTE: Do NOT reset HP/mana — bot was never killed

	// Clear all AI state so bot starts fresh in the new engine
	bot.hasWalkTarget = false;
	bot.pendingNavDest.clear();
	bot.walkTarget = Position();
	bot.currentPOI = nullptr;
	bot.pathFailCount = 0;
	bot.consecutivePOIFails = 0;
	bot.visitedPOIs.clear();
	bot.dwellUntil = 0;
	bot.hasDepotTarget = false;
	bot.returningHome = false;
	bot.lastChatTick = 0;
	bot.lastLogTick = 0;

	// Clear combat state
	bot.attackerId = 0;
	bot.pkTarget = 0;
	bot.combatDecision.clear();
	bot.combatStartTime = 0;
	bot.lastCombatProgress = 0;
	bot.lastAttackTime = 0;
	bot.lastHealTime = 0;
	bot.pvpManaSpent = 0;
	bot.ignoredAttackerId = 0;
	bot.ignoredHitBack = false;
	bot.defenseScanCooldown = 0;
	bot.hasPCPos = false;
	bot.seenPKers.clear();

	// Clear hunt state
	bot.huntScriptId = 0;
	bot.huntKillCount = 0;
	bot.huntTargetId = 0;
	bot.huntCooldownUntil = 0;
	bot.huntIgnoredMonsters.clear();
	bot.huntDebugKillLimit = 0;

	// Clear travel state
	bot.travelDestTownId = 0;
	bot.travelPhase.clear();
	bot.pendingHuntAfterTravel = false;
	bot.travelDestVerified = false;
	bot.triedRouteSources.clear();
	bot.lastRouteDestination.clear();

	// Clear city route state
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;

	// Clear floor change state
	resetFloorChange(bot);

	// Reset logging — auto-enabled when cast viewers join (preserve manual if viewer still watching)
	bot.verboseLog = false;
	bot.verboseLogManual = false;

	player->setFightMode(FIGHTMODE_ATTACK);

	// Re-equip gear (weapon may have decayed or been lost), but keep the backpack and what
	// the bot carries: the reload is an engine swap, not a fresh login (#48).
	equipBotKeepingSaveBase(bot, /*preserveBackpack=*/true); // #423: top-ups are not a reason to save

	// Mount roll, mirroring activateBot. Note this always re-rolls rather than hitting the
	// throttle: /cavebot reload destroys the BotEngine (destroyBotEngine before dlclose) and
	// reactivation runs against a fresh instance, so botMountWants_ is empty here. Restyling
	// on an explicit admin reload is fine, and it is also the only way to re-roll on demand
	// without waiting out MOUNT_REROLL_MIN_INTERVAL_MS when testing this.
	rollMountForReconnect(bot, player);

	// #27: the fresh engine does not know about a sleep started before the reload; a bed that still
	// names this bot is stale -- get up from it.
	finishBedWake(bot, player, "reload");

	bot.postActivationReroll = true;

	// cast=kept: was already broadcasting (awake at reload); cast=restored: #131's case.
	botlog::debug("[BotEngine] Reactivated bot '{}' for reload (guid={}, pos=({},{},{})) cast={}",
		player->getName(), guid, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
		castWasOn ? "kept" : "restored");
	return true;
}

void BotEngine::teleportToTemple(BotState& bot, bool rescue) {
	auto player = bot.getPlayer();
	if (!player) return;
	auto town = player->getTown();
	if (!town) return;

	// Use temple position directly from towns.xml — same as /town command
	auto templePos = town->getTemplePosition();
	// #104: the engine's "teleport home" is a rescue and is hidden from watchers; admin commands
	// and the reload path ask for the plain jump.
	if (rescue) {
		BOT_RESCUE_TELEPORT(bot, player, templePos, true);
	} else {
		BOT_TELEPORT(player, templePos, true);
	}
	bot.currentPos = templePos;

	// Update navigation townId to match actual position
	uint32_t detectedTown = findNearestTown(templePos);
	if (detectedTown > 0) {
		bot.townId = detectedTown;
		auto nameIt = travelTownNames_.find(detectedTown);
		auto detectedTownObj = g_game().map.towns.getTown(detectedTown);
		bot.townName = nameIt != travelTownNames_.end() ? nameIt->second :
			(detectedTownObj ? detectedTownObj->getName() : "");
	}
}

uint32_t BotEngine::findNearestTown(const Position& pos) const {
	// #389: reachability-aware, without planning (cached planner verdicts only). townPickCore is not const
	// because pickBotTown's planning writes caches; with planGuid 0 it only reads them, so the cast is safe.
	uint32_t straight = 0;
	const char* why = "straight";
	return const_cast<BotEngine*>(this)->townPickCore(pos, 0, straight, why);
}

uint32_t BotEngine::townPickCore(const Position& pos, uint32_t planGuid, uint32_t& straight, const char*& why, int32_t* estOut,
	bool* pendingOut) {
	why = "straight";
	straight = 0;
	if (estOut) {
		*estOut = -1;
	}
	if (pendingOut) {
		*pendingOut = false;
	}
	// Skip detection while bot is on the Adventurer's Stone island/dungeon — none of the
	// towns geographically nearby (Rookgaard at 112 tiles) are actually reachable from
	// the island via normal travel. Returning 0 means callers (syncTownIdToPos, the
	// auto-detect block at ~line 5168) leave bot.townId unchanged → bot retains its
	// origin town until the Adv Stone return MoveEvent teleports it back to the actual
	// origin temple, at which point this function returns the correct town normally.
	if (isOnAdvStoneIsland(pos)) return 0;

	// #171: skip towns with no bot data. Cobra Bastion's temple (33397,32651,7) is not even PZ and
	// sits in a cobra spawn; a bot assigned there (or to Gray Beach, Candia, Rookgaard, ...) has no
	// POI, route or boat, so every reroll bin fails and it dwells where it stands forever. If no
	// data is loaded at all (poisoned load), keep the old all-towns behaviour.
	const bool filter = !cityPOIs_.empty();
	struct Cand {
		int32_t d;
		uint32_t id;
		Position temple;
	};
	std::array<Cand, 64> cands {};
	size_t n = 0;
	for (const auto& [id, town] : g_game().map.towns.getTowns()) {
		if (id == 0 || !town) continue;
		if (filter && !isServiceableTown(id)) continue;
		if (n == cands.size()) break;
		const auto tp = town->getTemplePosition();
		const int32_t d = std::max(
			std::abs(static_cast<int32_t>(pos.x) - static_cast<int32_t>(tp.x)),
			std::abs(static_cast<int32_t>(pos.y) - static_cast<int32_t>(tp.y)));
		cands[n++] = Cand { d, id, tp };
	}
	if (n == 0) return 0;
	std::sort(cands.begin(), cands.begin() + static_cast<std::ptrdiff_t>(n), [](const Cand& a, const Cand& b) {
		return a.d != b.d ? a.d < b.d : a.id < b.id;
	});
	straight = cands[0].id;
	if (townPickOff_ || zTownReach_.empty()) {
		return straight;
	}

	// #389: the straight-line temple can be across the sea (Arator, Forbidden Lands (32944,32483,9):
	// Darashia at 269 tiles, NO-ROUTE; Ankrahmun at 368, 12 hops). The town-reach table rules temples out,
	// the planner confirms them. Round 4 (fail safe): a 0 bit alone never moves a bot -- the table missed
	// Krailos' scripted z7->z8 entrance and put every Krailos street bot in Issavi, which the planner also
	// refused. Another town wins only when the planner positively routes to it.
	int64_t comp = -1;
	const uint64_t mask = zTownReachMask(pos, comp);
	if (comp < 0) {
		return straight; // a tile the labels do not cover (a stair, water): no verdict
	}
	auto allowed = [&](uint32_t id) {
		return id >= 64 || ((mask >> id) & 1) != 0;
	};
	const bool straightAllowed = allowed(straight);
	if (straightAllowed && cands[0].d <= TOWN_PICK_NEAR) {
		return straight; // the common case (a bot in or near a town): no planner
	}
	uint32_t bestId = 0;
	int32_t bestEst = INT32_MAX;
	int tries = 0;
	bool anyAlt = false, pending = false;
	for (size_t i = 0; i < n; ++i) {
		const Cand& c = cands[i];
		if (!allowed(c.id)) {
			continue;
		}
		anyAlt = anyAlt || c.id != straight;
		if (tries >= TOWN_PICK_TRIES) {
			break;
		}
		tries++;
		const int32_t v = townPickPlanVerdict(comp, c.id, pos, townPickAnchor(c.id, c.temple), planGuid);
		if (v == -2) {
			pending = true; // unknown yet: the caller keeps what it has, a later call asks again
			break;
		}
		// Round 5: the straight-line town competes on its estimate like the others (it used to win as soon as
		// it routed). With the settle cap raised, Darashia DOES route from Arator's tile (592 tiles, 14 hops)
		// but Ankrahmun is the shorter walk (488, 12). Ties go to the nearer temple (sorted, strict <).
		if (v >= 0 && v < bestEst) {
			bestEst = v;
			bestId = c.id;
		}
	}
	if (pending) {
		if (pendingOut) {
			*pendingOut = true;
		}
		why = "pending";
		return straight;
	}
	if (!bestId) {
		// Nothing positively routed: keep the straight-line town (round 4). `noalt`: the table allows no
		// temple at all (a levitate-only mountain, an island); `failsafe`: it allowed some, the planner none.
		why = anyAlt || straightAllowed ? "failsafe" : "noalt";
		return straight;
	}
	if (bestId != straight) {
		why = "reach";
	}
	if (estOut) {
		*estOut = bestEst;
	}
	return bestId;
}

Position BotEngine::townPickAnchor(uint32_t townId, const Position& temple) const {
	if (auto it = cityPOIs_.find(townId); it != cityPOIs_.end()) {
		for (const auto& poi : it->second) {
			if (poi.type == POIType::TEMPLE) {
				return poi.pos;
			}
		}
	}
	return temple;
}

bool BotEngine::townPickKeepable(const Position& pos, uint32_t townId, uint32_t huntTownId) const {
	if (townId == 0 || !isServiceableTown(townId) || isOnAdvStoneIsland(pos)) {
		return false;
	}
	const auto town = g_game().map.towns.getTown(townId);
	if (!town) {
		return false;
	}
	const Position tp = town->getTemplePosition();
	if (std::max(std::abs(static_cast<int32_t>(pos.x) - static_cast<int32_t>(tp.x)),
	             std::abs(static_cast<int32_t>(pos.y) - static_cast<int32_t>(tp.y))) > TOWN_PICK_KEEP_MAX) {
		return false;
	}
	int64_t comp = -1;
	const uint64_t mask = zTownReachMask(pos, comp);
	if (comp < 0 || (townId < 64 && ((mask >> townId) & 1) == 0)) {
		return false;
	}
	if (townId == huntTownId) {
		return true; // its hunt's town (LEAVING walks the script's travel_from back to it)
	}
	// Round 6: a route the planner found from this component, not the table's word alone.
	const uint64_t key = (static_cast<uint64_t>(comp) << 8) | (townId & 0xFF);
	const auto it = townPickPlans_.find(key);
	return it != townPickPlans_.end() && it->second.est >= 0 && OTSYS_TIME() - it->second.atMs < TOWN_PICK_PLAN_TTL_MS;
}

int32_t BotEngine::townPickPlanVerdict(int64_t comp, uint32_t townId, const Position& from, const Position& temple, uint32_t planGuid) {
	const uint64_t key = (static_cast<uint64_t>(comp) << 8) | (townId & 0xFF);
	const int64_t now = OTSYS_TIME();
	const bool admin = planGuid == TOWN_PICK_ADMIN_GUID;
	if (auto it = townPickPlans_.find(key); it != townPickPlans_.end()) {
		const auto& e = it->second;
		if (e.est == TOWN_PICK_EST_QUEUED) {
			if (!admin && now - e.atMs < TOWN_PICK_QUEUED_TTL_MS) {
				if (planGuid != 0) {
					townPick5m_.waiting++;
				}
				return -2; // queued or being planned
			}
		} else if (e.est == TOWN_PICK_EST_UNKNOWN) {
			if (!admin && now - e.atMs < TOWN_PICK_UNKNOWN_TTL_MS) {
				return -2; // the planner could not decide (settle cap / slice limit): not asked again yet
			}
		} else if (now - e.atMs < TOWN_PICK_PLAN_TTL_MS) {
			const int32_t here = e.estFrom(from); // #410: the asking tile, not the first requester's
			if (e.est >= 0) {
				const uint32_t shift = static_cast<uint32_t>(std::abs(here - e.est));
				if (shift >= 20) {
					townPick5m_.rebased++;
					townPick5m_.rebasedMax = std::max(townPick5m_.rebasedMax, shift);
				}
			}
			return here;
		}
	}
	if (planGuid == 0) {
		return -2;
	}
	if (townPickPlans_.size() >= TOWN_PICK_PLAN_CACHE_MAX) {
		townPickPlans_.clear();
		townPickJobReset("cache-full");
	}
	if (!admin) {
		// Round 5: a bot never plans in its own tick (round 4 capped that at 6 ms and it could not finish a
		// 12-hop search: plans aborted, the answer never came). Queue the pair for townPickJobTick.
		if (townPickQueue_.size() >= TOWN_PICK_QUEUE_MAX) {
			townPick5m_.queueFull++;
			return -2;
		}
		townPickQueue_.push_back(TownPickReq { key, from, temple });
		townPickPlans_[key] = TownPickPlan { TOWN_PICK_EST_QUEUED, now };
		townPick5m_.queued++;
		return -2;
	}
	// Admin (`/cavebot townpick x,y,z`): one synchronous search, forGuid 0 (no deadline, no just-used
	// portal, no level doors), no negative cache, the town-pick settle cap.
	const auto savedResult = lastZPlanResult_;
	const bool savedArmed = lastZPlanBackoffArmed_;
	const bool savedGate = lastZPlanGateRefused_;
	const bool savedClean = lastZPlanCleanFail_;
	const bool savedCap = lastZPlanCapHit_;
	const bool savedStalled = lastZPlanStalled_; // #310
	const bool savedNoNeg = zPlanBenchNoNeg_;
	const uint32_t savedSettles = zPlanMaxExpansionsOverride_;
	zPlanBenchNoNeg_ = true;
	zPlanMaxExpansionsOverride_ = TOWN_PICK_MAX_SETTLES;
	std::vector<botnav::ZRouteHop> hops;
	const bool ok = zPlanFullRoute(from, temple, hops, false, 0);
	const bool clean = lastZPlanCleanFail_;
	const bool cap = lastZPlanCapHit_;
	lastZPlanResult_ = savedResult;
	lastZPlanBackoffArmed_ = savedArmed;
	lastZPlanGateRefused_ = savedGate;
	lastZPlanCleanFail_ = savedClean;
	lastZPlanCapHit_ = savedCap;
	lastZPlanStalled_ = savedStalled;
	zPlanBenchNoNeg_ = savedNoNeg;
	zPlanMaxExpansionsOverride_ = savedSettles;
	townPick5m_.plans++;
	int32_t est = -1;
	TownPickPlan plan;
	if (ok) {
		est = 0;
		Position cur = from;
		for (const auto& h : hops) {
			est += botnav::zCheb(cur, h.portal.pos) + 1;
			cur = h.portal.landing;
		}
		est += botnav::zCheb(cur, temple);
		plan.entry = hops.empty() ? temple : hops.front().portal.pos; // #410
		plan.tail = est - botnav::zCheb(from, plan.entry);
	} else if (cap || !clean) {
		townPick5m_.capMiss += cap ? 1 : 0;
		townPick5m_.unclean += cap ? 0 : 1;
		townPickPlans_[key] = TownPickPlan { TOWN_PICK_EST_UNKNOWN, now };
		return -2;
	} else {
		townPick5m_.planNo++;
	}
	plan.est = est;
	plan.atMs = now;
	townPickPlans_[key] = plan;
	return est;
}

void BotEngine::townPickJobReset(const char* why) {
	if (townPickJob_.active) {
		botlog::debug("[TOWN_PICK] search dropped ({}) after {} slices", why, townPickJob_.slices);
	}
	townPickJob_ = TownPickJob {};
	townPickResume_.reset();
	townPickQueue_.clear();
	// Queued markers would block their pairs until TOWN_PICK_QUEUED_TTL_MS: drop them.
	std::erase_if(townPickPlans_, [](const auto& kv) {
		return kv.second.est == TOWN_PICK_EST_QUEUED;
	});
}

void BotEngine::townPickJobTick() {
	// Round 6: never stack a slice on a tick that is already long.
	if (s_tickBodyStartMs > 0 && botMonoMs() - s_tickBodyStartMs > TOWN_PICK_BUSY_TICK_MS) {
		townPick5m_.skippedBusy++;
		return;
	}
	if (!townPickJob_.active) {
		// Skip requests already answered (a pair re-queued after TOWN_PICK_QUEUED_TTL_MS, or one an admin
		// `townpick x,y,z` planned meanwhile).
		while (!townPickQueue_.empty()) {
			const auto it = townPickPlans_.find(townPickQueue_.front().key);
			if (it != townPickPlans_.end() && it->second.est == TOWN_PICK_EST_QUEUED) {
				break;
			}
			townPickQueue_.pop_front();
		}
		if (townPickQueue_.empty() || !zGraphReady_) {
			return;
		}
		townPickJob_ = TownPickJob {};
		townPickJob_.active = true;
		townPickJob_.req = townPickQueue_.front();
		townPickQueue_.pop_front();
		townPickJob_.startMs = OTSYS_TIME();
		townPickJob_.graphTag = { zGraph_.portals().data(), zGraph_.size() };
		townPickResume_.reset();
	}
	// A graph rebuild between two slices invalidates every saved portal index (as for the admin jobs).
	if (!zGraphReady_ || townPickJob_.graphTag.first != zGraph_.portals().data() || townPickJob_.graphTag.second != zGraph_.size()) {
		townPickJobReset("graph changed");
		return;
	}
	auto& job = townPickJob_;
	auto noteSlice = [&](const std::chrono::steady_clock::time_point& t0, const char* phase, uint32_t settles) {
		const auto us = static_cast<uint32_t>(std::min<int64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count(), UINT32_MAX));
		townPick5m_.slices++;
		townPick5m_.maxSliceUs = std::max(townPick5m_.maxSliceUs, us);
		if (us > TOWN_PICK_SLOW_SLICE_US) {
			townPick5m_.slowSlices++;
			const int64_t now = OTSYS_TIME();
			if (now - townPickSlowLogMs_ >= 60000) {
				townPickSlowLogMs_ = now;
				botlog::debug("[TOWN_PICK] slow slice us={} phase={} settles={} slice={} from=({},{},{}) to=({},{},{}) reachCache={}", us,
					phase, settles, job.slices, job.req.from.x, job.req.from.y, job.req.from.z, job.req.to.x, job.req.to.y, job.req.to.z,
					zReachCache_.size());
			}
		}
	};
	// Round 6: the end floods (up to Z_END_LEG_BUDGET cells each) get a slice of their own, then stay pinned.
	if (job.phase < 2) {
		const auto t0 = std::chrono::steady_clock::now();
		const bool from = job.phase == 0;
		(from ? job.fromField : job.toField) = zWalkStepsFrom(from ? job.req.from : job.req.to);
		job.phase++;
		job.slices++;
		noteSlice(t0, from ? "flood_from" : "flood_to", 0);
		return;
	}
	{
		const int64_t expiry = OTSYS_TIME() + Z_REACH_TTL_MS;
		for (const auto& [pos, field] : { std::pair { job.req.from, job.fromField }, std::pair { job.req.to, job.toField } }) {
			if (field && zReachCache_.find(botTileKey(pos)) == zReachCache_.end()) {
				zReachCache_[botTileKey(pos)] = { field, expiry }; // evicted by the live planner meanwhile: put it back
			}
		}
	}
	const auto savedResult = lastZPlanResult_;
	const bool savedArmed = lastZPlanBackoffArmed_;
	const bool savedGate = lastZPlanGateRefused_;
	const bool savedClean = lastZPlanCleanFail_;
	const bool savedCap = lastZPlanCapHit_;
	const bool savedStalled = lastZPlanStalled_; // #310
	const bool savedNoNeg = zPlanBenchNoNeg_;
	const uint32_t savedSettles = zPlanMaxExpansionsOverride_;
	const auto t0 = std::chrono::steady_clock::now();
	// An admin-slice search (forGuid 0: no just-used portal, no level doors, blacklist ignored) on its own
	// resumable state, the negative cache skipped, the town-pick settle cap.
	zAdminSliceMode_ = true;
	zAdminAborted_ = false;
	zAdminDeadlineMs_ = botnav::zSteadyMs() + TOWN_PICK_SLICE_MS;
	zSliceResume_ = &townPickResume_;
	zSliceScratch_ = &townPickScratch_;
	zPlanBenchNoNeg_ = true;
	zPlanMaxExpansionsOverride_ = TOWN_PICK_MAX_SETTLES;
	std::vector<botnav::ZRouteHop> hops;
	const bool ok = zPlanFullRoute(job.req.from, job.req.to, hops);
	const bool aborted = !ok && zAdminAborted_;
	const bool clean = lastZPlanCleanFail_;
	const bool cap = lastZPlanCapHit_;
	zAdminSliceMode_ = false;
	zSliceResume_ = nullptr;
	zSliceScratch_ = nullptr;
	zPlanBenchNoNeg_ = savedNoNeg;
	zPlanMaxExpansionsOverride_ = savedSettles;
	lastZPlanResult_ = savedResult;
	lastZPlanBackoffArmed_ = savedArmed;
	lastZPlanGateRefused_ = savedGate;
	lastZPlanCleanFail_ = savedClean;
	lastZPlanCapHit_ = savedCap;
	lastZPlanStalled_ = savedStalled;
	job.slices++;
	noteSlice(t0, "search", townPickResume_.expansions);
	if (aborted && job.slices < TOWN_PICK_MAX_SLICES) {
		return; // resumes next tick
	}
	const int64_t now = OTSYS_TIME();
	const uint64_t key = job.req.key;
	townPick5m_.plans++;
	if (ok) {
		int32_t est = 0;
		Position cur = job.req.from;
		for (const auto& h : hops) {
			est += botnav::zCheb(cur, h.portal.pos) + 1;
			cur = h.portal.landing;
		}
		est += botnav::zCheb(cur, job.req.to);
		TownPickPlan plan { est, now };
		plan.entry = hops.empty() ? job.req.to : hops.front().portal.pos; // #410: re-based per asking tile
		plan.tail = est - botnav::zCheb(job.req.from, plan.entry);
		townPickPlans_[key] = plan;
	} else if (aborted || cap || !clean) {
		// Not a verdict: the settle cap, the slice limit, or (forGuid 0 cannot have them) a personal "no".
		townPick5m_.capMiss += (aborted || cap) ? 1 : 0;
		townPick5m_.unclean += (aborted || cap) ? 0 : 1;
		townPickPlans_[key] = TownPickPlan { TOWN_PICK_EST_UNKNOWN, now };
		botlog::debug("[TOWN_PICK] search undecided from=({},{},{}) to=({},{},{}) why={} slices={} s={}", job.req.from.x,
			job.req.from.y, job.req.from.z, job.req.to.x, job.req.to.y, job.req.to.z, aborted ? "slices" : (cap ? "settle_cap" : "unclean"),
			job.slices, (now - job.startMs) / 1000);
	} else {
		townPick5m_.planNo++;
		townPickPlans_[key] = TownPickPlan { -1, now };
	}
	townPickResume_.reset();
	job = TownPickJob {};
}

uint32_t BotEngine::pickBotTown(const BotState& bot, const char* site) {
	townPick5m_.picks++;
	const Position& pos = bot.currentPos;
	uint32_t straight = 0;
	const char* why = "straight";
	int32_t est = -1;
	uint32_t chosen = 0;
	// (a) Out on a hunt, the bot is in its hunt's town: the script's own travel_from is its way back, and
	// the hibernated twin never re-reads the town while patrolling, so this also keeps the two alike.
	// LEAVING is excluded on purpose: a travel_from may end in another town, and the RESUPPLYING sync
	// (bot_hunt.cpp, the virtual LEAVING end) must read where the bot IS.
	const bool onHunt = bot.huntScriptId != 0 && bot.huntTownId != 0
		&& (bot.huntPhase == HuntPhase::TRAVEL_TO || bot.huntPhase == HuntPhase::PATROLLING)
		&& (bot.state == BotAIState::HUNTING || bot.state == BotAIState::COMBAT || bot.state == BotAIState::FLEEING);
	if (onHunt && !townPickOff_ && isServiceableTown(bot.huntTownId)) {
		const uint32_t posTown = townPickCore(pos, 0, straight, why); // cache only: the straight pick for the log
		int64_t comp = -1;
		const uint64_t mask = zTownReachMask(pos, comp);
		if (posTown != 0 && (bot.huntTownId >= 64 || ((mask >> bot.huntTownId) & 1) != 0)) {
			chosen = bot.huntTownId;
			why = chosen == straight ? "straight" : "hunt";
		}
	}
	// (a1) #67: a Mini World Change portal hunt (Nightmare Isles) keeps its own town from the walk out to the
	// walk home, LEAVING included: the isle reaches no town on foot, so (a)'s reach mask and the fallback
	// below read it as Roshamuul, and its travel_from ends in the hunt's town. Live and virtual alike.
	if (chosen == 0 && !townPickOff_ && bot.huntScriptId != 0 && bot.huntTownId != 0 && isServiceableTown(bot.huntTownId)
	    && (bot.huntPhase == HuntPhase::TRAVEL_TO || bot.huntPhase == HuntPhase::PATROLLING || bot.huntPhase == HuntPhase::LEAVING)
	    && (bot.state == BotAIState::HUNTING || bot.state == BotAIState::COMBAT || bot.state == BotAIState::FLEEING)) {
		if (straight == 0) {
			townPickCore(pos, 0, straight, why); // cache only: the straight pick for the log
		}
		if (seasonHuntKeepsTown(bot, straight)) {
			chosen = bot.huntTownId;
			why = chosen == straight ? "straight" : "season";
		}
	}
	// (a2) inside an event site's region the bot is in the site's town. The authored event leg
	// ends as a city walk (huntScriptId = 0, IDLE), so (a) stops covering it on arrival; Cake Keep Isle
	// (33305,32066,7) is > TOWN_PICK_NEAR from every temple and no town routes from it (the boat is an NPC
	// ride), so the pick fell back to the straight-line temple: Feyrist. Only inside the region: on the way
	// there the run's nextLeg reads bot.townId to decide whether a town leg is still needed.
	if (chosen == 0 && !townPickOff_ && !eventRuns_.empty()) {
		if (const auto eit = eventRuns_.find(bot.guid); eit != eventRuns_.end()) {
			const auto* site = eventSite(eit->second);
			const botevent::Pt p { static_cast<int32_t>(pos.x), static_cast<int32_t>(pos.y), static_cast<int32_t>(pos.z) };
			if (site && site->townId != 0 && isServiceableTown(site->townId) && site->region.contains(p)) {
				townPickCore(pos, 0, straight, why); // cache only: the straight pick for the log
				chosen = site->townId;
				why = chosen == straight ? "straight" : "event";
			}
		}
	}
	if (chosen == 0) {
		bool pending = false;
		chosen = townPickCore(pos, bot.guid, straight, why, &est, &pending);
		if (pending) {
			// A verdict is still unknown (queued, being planned): keep the town the bot has rather than flip
			// to the straight-line one and back -- but only a town it can walk to from here (round 5: at boot
			// a restored journey kept its DB town 22 on Krailos' streets and was rescued to Issavi). Else the
			// straight-line pick, as on main.
			if (townPickKeepable(pos, bot.townId, bot.huntScriptId != 0 ? bot.huntTownId : 0)) {
				townPick5m_.kept++;
				return bot.townId;
			}
			townPick5m_.keepRefused++;
			// Round 6: ask the planner about the town it had, so a real route can be kept next time.
			if (bot.townId != 0 && bot.townId != straight && isServiceableTown(bot.townId)) {
				if (const auto town = g_game().map.towns.getTown(bot.townId)) {
					int64_t comp = -1;
					const uint64_t mask = zTownReachMask(pos, comp);
					if (comp >= 0 && (bot.townId >= 64 || ((mask >> bot.townId) & 1) != 0)) {
						townPickPlanVerdict(comp, bot.townId, pos, townPickAnchor(bot.townId, town->getTemplePosition()), bot.guid);
					}
				}
			}
		}
	}
	if (chosen == 0) {
		return 0;
	}
	if (!std::strcmp(why, "noalt")) {
		townPick5m_.noAlt++;
		why = "straight";
	} else if (!std::strcmp(why, "failsafe")) {
		townPick5m_.failSafe++;
		why = "straight";
	} else if (!std::strcmp(why, "pending")) {
		why = "straight";
	}
	if (chosen == straight) {
		townPickLast_.erase(bot.guid);
		return chosen;
	}
	(!std::strcmp(why, "hunt") || !std::strcmp(why, "season") ? townPick5m_.hunt : (!std::strcmp(why, "event") ? townPick5m_.event : townPick5m_.reach))++;
	const uint64_t key = (static_cast<uint64_t>(straight) << 32) | chosen;
	if (auto& last = townPickLast_[bot.guid]; last != key) {
		last = key;
		townPick5m_.logged++;
		auto nameOf = [&](uint32_t id) -> std::string {
			if (auto it = travelTownNames_.find(id); it != travelTownNames_.end()) {
				return it->second;
			}
			const auto t = g_game().map.towns.getTown(id);
			return t ? t->getName() : "?";
		};
		botlog::debug("[TOWN_PICK] bot='{}' at=({},{},{}) straight={}:{} chosen={}:{} why={} site={} est={} hunt={} state={}{}",
			bot.name, pos.x, pos.y, pos.z, straight, nameOf(straight), chosen, nameOf(chosen), why, site, est, bot.huntScriptId,
			botStateName(bot.state), bot.hibernated ? " virtual=1" : "");
	}
	return chosen;
}

void BotEngine::townPickSummaryTick() {
	const int64_t now = OTSYS_TIME();
	if (townPick5mAt_ == 0) {
		townPick5mAt_ = now;
		return;
	}
	if (now - townPick5mAt_ < 300000) {
		return;
	}
	townPick5mAt_ = now;
	const auto& s = townPick5m_;
	// #389 acceptance: every override is a hunt town or a routed one; overriding = bots whose town is not
	// the straight pick.
	// kept / keepRefused = pending picks that kept the current town / fell back to straight (round 5);
	// failSafe = straight kept because no other town was routed; queued/waiting/slices/maxSliceUs = the
	// background search (one at a time, TOWN_PICK_SLICE_MS per tick); capMiss = searches the settle cap or
	// slice limit stopped (cached as unknown, never as NO); unclean = personal "no"s (not cached).
	botlog::debug("[TOWN_PICK] 5m picks={} hunt={} event={} reach={} noalt={} failSafe={} kept={} keepRefused={} switched={} logged={} "
		"queued={} queueFull={} waiting={} plans={} planNo={} capMiss={} unclean={} slices={} maxSliceUs={} slowSlices={} skippedBusy={} "
		"rebased={} rebasedMax={} queue={} cache={} overriding={} table={}{}",
		s.picks, s.hunt, s.event, s.reach, s.noAlt, s.failSafe, s.kept, s.keepRefused, s.switched, s.logged, s.queued, s.queueFull, s.waiting,
		s.plans, s.planNo, s.capMiss, s.unclean, s.slices, s.maxSliceUs, s.slowSlices, s.skippedBusy, s.rebased, s.rebasedMax,
		townPickQueue_.size(), townPickPlans_.size(),
		townPickLast_.size(), zTownReach_.empty() ? "none" : "on", townPickOff_ ? " OFF" : "");
	townPick5m_ = TownPickStats {};
}

std::string BotEngine::townPickCommand(const std::string& arg) {
	if (arg == "on" || arg == "off") {
		townPickOff_ = arg == "off";
		townPickLast_.clear();
		return fmt::format("[TOWN_PICK] {} (off = straight-line picks only; resets on engine load)", townPickOff_ ? "off" : "on");
	}
	int px = 0, py = 0, pz = 0;
	if (std::sscanf(arg.c_str(), "%d,%d,%d", &px, &py, &pz) == 3) {
		const Position p(static_cast<uint16_t>(px), static_cast<uint16_t>(py), static_cast<uint8_t>(pz));
		uint32_t straight = 0;
		const char* why = "straight";
		int32_t est = -1;
		const uint32_t chosen = townPickCore(p, TOWN_PICK_ADMIN_GUID, straight, why, &est);
		int64_t comp = -1;
		const uint64_t mask = zTownReachMask(p, comp);
		std::string allowedList;
		for (const auto& [id, town] : g_game().map.towns.getTowns()) {
			if (id == 0 || id >= 64 || !town || !isServiceableTown(id) || !((mask >> id) & 1)) {
				continue;
			}
			const auto tp = town->getTemplePosition();
			const int32_t d = std::max(std::abs(px - static_cast<int32_t>(tp.x)), std::abs(py - static_cast<int32_t>(tp.y)));
			std::string v = "?";
			if (comp >= 0) {
				const uint64_t key = (static_cast<uint64_t>(comp) << 8) | (id & 0xFF);
				if (auto it = townPickPlans_.find(key); it != townPickPlans_.end()) {
					// #410: re-based on this tile; "(planned N)" = the first requester's figure when it differs.
					const auto& e = it->second;
					const Position here(static_cast<uint16_t>(px), static_cast<uint16_t>(py), static_cast<uint8_t>(pz));
					v = e.est == TOWN_PICK_EST_QUEUED ? "queued"
						: (e.est == TOWN_PICK_EST_UNKNOWN ? "unknown" : (e.est < 0 ? "NO" : std::to_string(e.estFrom(here))));
					if (e.est >= 0 && e.estFrom(here) != e.est) {
						v += fmt::format("(planned {})", e.est);
					}
				}
			}
			allowedList += fmt::format(" {}@{}:{}", townLabel(id), d, v);
		}
		std::string out = fmt::format("[TOWN_PICK] at=({},{},{}) comp={} straight={} chosen={} why={} est={} | table allows (id@dist:planEst):{}",
			px, py, pz, comp, townLabel(straight), townLabel(chosen), why, est, allowedList.empty() ? " none" : allowedList);
		// Round 6: `townpick x,y,z route [town]` lists the admin plan's hops to the chosen (or given) town's
		// anchor, with each portal's kind and jump (a teleport's jump is why an estimate can undercut the
		// straight-line distance).
		if (const auto r = arg.find(" route"); r != std::string::npos) {
			uint32_t routeTown = chosen;
			if (r + 7 < arg.size()) {
				routeTown = static_cast<uint32_t>(std::atoi(arg.c_str() + r + 7));
			}
			if (const auto town = g_game().map.towns.getTown(routeTown)) {
				const Position target = townPickAnchor(routeTown, town->getTemplePosition());
				const bool savedNoNeg = zPlanBenchNoNeg_;
				const uint32_t savedSettles = zPlanMaxExpansionsOverride_;
				const auto savedResult = lastZPlanResult_;
				const bool savedArmed = lastZPlanBackoffArmed_;
				const bool savedGate = lastZPlanGateRefused_;
				const bool savedClean = lastZPlanCleanFail_;
				const bool savedCap = lastZPlanCapHit_;
				const bool savedStalled = lastZPlanStalled_; // #310
				zPlanBenchNoNeg_ = true;
				zPlanMaxExpansionsOverride_ = TOWN_PICK_MAX_SETTLES;
				std::vector<botnav::ZRouteHop> hops;
				const bool ok = zPlanFullRoute(p, target, hops, false, 0);
				const bool cap = lastZPlanCapHit_;
				zPlanBenchNoNeg_ = savedNoNeg;
				zPlanMaxExpansionsOverride_ = savedSettles;
				lastZPlanResult_ = savedResult;
				lastZPlanBackoffArmed_ = savedArmed;
				lastZPlanGateRefused_ = savedGate;
				lastZPlanCleanFail_ = savedClean;
				lastZPlanCapHit_ = savedCap;
				lastZPlanStalled_ = savedStalled;
				out += fmt::format("\n[TOWN_PICK] route to {} anchor ({},{},{}): {}", routeTown, target.x, target.y, target.z,
					ok ? fmt::format("{} hops", hops.size()) : (cap ? "settle cap" : "no route"));
				Position cur = p;
				int32_t estSum = 0;
				for (const auto& h : hops) {
					const int32_t leg = botnav::zCheb(cur, h.portal.pos);
					estSum += leg + 1;
					out += fmt::format("\n  {} ({},{},{})->({},{},{}) leg={} jump={}", botnav::zPortalKindName(h.portal.kind), h.portal.pos.x,
						h.portal.pos.y, h.portal.pos.z, h.portal.landing.x, h.portal.landing.y, h.portal.landing.z, leg,
						botnav::zCheb(h.portal.pos, h.portal.landing));
					cur = h.portal.landing;
				}
				if (ok) {
					out += fmt::format("\n  est={} (last leg {})", estSum + botnav::zCheb(cur, target), botnav::zCheb(cur, target));
				}
			}
		}
		botlog::debug("{}", out);
		return out;
	}
	const auto& s = townPick5m_;
	return fmt::format("[TOWN_PICK] {} table={} towns={} cache={} overriding={} queue={} search={} | this 5m: picks={} hunt={} reach={} "
		"noalt={} failSafe={} kept={} keepRefused={} switched={} queued={} waiting={} plans={} planNo={} capMiss={} unclean={} "
		"slices={} maxSliceUs={}  (usage: townpick [on|off|x,y,z [route [town]]])",
		townPickOff_ ? "OFF" : "on", zTownReach_.empty() ? "none" : std::to_string(zTownReach_.size()) + " comps", zTownReachTowns_,
		townPickPlans_.size(), townPickLast_.size(), townPickQueue_.size(), townPickJob_.active ? std::to_string(townPickJob_.slices) + " slices" : "idle",
		s.picks, s.hunt, s.reach, s.noAlt, s.failSafe, s.kept, s.keepRefused, s.switched, s.queued, s.waiting, s.plans, s.planNo,
		s.capMiss, s.unclean, s.slices, s.maxSliceUs);
}

bool BotEngine::isServiceableTown(uint32_t townId) const {
	auto it = cityPOIs_.find(townId);
	return it != cityPOIs_.end() && !it->second.empty();
}

int32_t BotEngine::distToNearestServiceableTemple(const Position& pos) const {
	int32_t best = INT32_MAX;
	for (const auto& [id, town] : g_game().map.towns.getTowns()) {
		if (id == 0 || !town || !isServiceableTown(id)) continue;
		const auto tp = town->getTemplePosition();
		best = std::min(best, std::max(
			std::abs(static_cast<int32_t>(pos.x) - static_cast<int32_t>(tp.x)),
			std::abs(static_cast<int32_t>(pos.y) - static_cast<int32_t>(tp.y))));
	}
	return best;
}

void BotEngine::syncTownIdToPos(BotState& bot) {
	// Fixes the townId/currentPos desync that produces "stuck at boat route" bots:
	// activateBot sets townId from player->getTown() (DB home) and `active x,y,z`
	// short-circuit updates currentPos without townId — both leave the field stale
	// relative to the physical position. Stuck bots can't move so the movement-gated
	// auto-detect at line 5144 never re-fires (chicken-and-egg). This helper is the
	// proactive sync called at every site where currentPos changes.
	// #389: pickBotTown -- the hunt's town out on a hunt, else a reachable one (not merely the nearest
	// temple in a straight line). Live and hibernated callers alike.
	uint32_t detected = pickBotTown(bot, "sync");
	if (detected == 0 || detected == bot.townId) return;  // no-op on detection failure or already-correct
	uint32_t oldTownId = bot.townId;
	bot.townId = detected;
	noteTownSwitch();
	auto nameIt = travelTownNames_.find(detected);
	auto detectedTownObj = g_game().map.towns.getTown(detected);
	bot.townName = nameIt != travelTownNames_.end() ? nameIt->second :
		(detectedTownObj ? detectedTownObj->getName() : "");
	castLog(bot, fmt::format("TOWN_SYNC: pos=({},{},{}) {}->{}",
		bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, oldTownId, detected));
}

// ============================================================================
// Recovery route — navigate back instead of teleporting
// ============================================================================

bool BotEngine::findNearestRecoveryRoute(BotState& bot) {
	// #228: a "way home" for a bot already standing in town is a walk away from it. The recovery search
	// keys on Chebyshev distance to any script's waypoints, so next to a temple it picks the nearest
	// hunt's approach and marches the bot out along it -- soak 2026-11-24: lv1143 / lv1005 bots handed
	// Thais' lv8-100 'Wasp Cave Thais Spear' at the temple after a death; on the fix build, a bot
	// LEAVING from the Yalahar temple on 'Yalahar Elves' skip-chained 4 waypoints. Every caller has a
	// fallback for "no route" (temple teleport, idle), which for a bot this close is a no-op.
	BotCostScope costScope(BCB_RECOVER); // #395
	if (auto player = bot.getPlayer()) {
		const Position at = player->getPosition();
		const auto homeTown = player->getTown();
		for (const auto& town : { homeTown, g_game().map.towns.getTown(bot.townId) }) {
			if (!town) {
				continue;
			}
			const Position tp = town->getTemplePosition();
			if (std::abs(static_cast<int32_t>(at.z) - static_cast<int32_t>(tp.z)) <= 1
			    && std::max(std::abs(static_cast<int32_t>(at.x) - static_cast<int32_t>(tp.x)),
			                std::abs(static_cast<int32_t>(at.y) - static_cast<int32_t>(tp.y))) <= HUNT_ABORT_IN_TOWN_DIST) {
				botlog::debug("[RECOVERY_SKIP_INTOWN] bot='{}' at=({},{},{}) temple=({},{},{}) state={} phase={}",
					bot.name, at.x, at.y, at.z, tp.x, tp.y, tp.z, botStateName(bot.state), static_cast<int>(bot.huntPhase));
				return false;
			}
		}
	}
	// #247: rank candidates by whether the bot can WALK to the waypoint the recovery route starts at,
	// and how far that walk is -- not by straight-line distance to whatever waypoint matched. One
	// walk-step flood from the bot (the planner's own field: same passability, cache and 80-tile
	// window, which covers PATH_MAX_DIST) prices every candidate exactly; a waypoint the flood does not
	// reach but whose component on this floor is the bot's (a walk leaving the window) ranks after
	// every walkable one; anything else is unreachable on foot and is never chosen. Before: the
	// Chebyshev-nearest script won even across a wall (Valkephenc Gical, #238 soak), and a travel_to
	// match started its route at travel_from[0], at the far end of the hunt.
	// Without a built graph (no field) the old Chebyshev rule applies, logged reach=legacy.
	const Position at = bot.currentPos;
	const ZStepPtr reach = zGraphReady_ ? zWalkStepsFrom(at) : nullptr;
	auto compOf = [this](const Position& p) -> int64_t {
		// The flood's seed rule: the tile, else its first passable neighbour (zOracleVerdict's order).
		static constexpr int32_t kNbr[8][2] = { { 0, 1 }, { 0, -1 }, { 1, 0 }, { -1, 0 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 } };
		int64_t c = zPass_.passable(p.x, p.y, p.z) ? zLab_.at(zPass_, p.x, p.y, p.z) : -1;
		for (int k = 0; c < 0 && k < 8; ++k) {
			const int32_t x = p.x + kNbr[k][0], y = p.y + kNbr[k][1];
			if (zPass_.passable(x, y, p.z)) {
				c = zLab_.at(zPass_, x, y, p.z);
			}
		}
		return c;
	};
	const int64_t myComp = reach ? compOf(at) : -1;
	constexpr int64_t RECOVERY_COMP_RANK = 1000000; // same component, outside the flood: after every walkable one
	enum class RecReach : uint8_t { WALK, COMP, LEGACY, UNREACH };
	auto reachOf = [&](const Position& first, int64_t& cost) -> RecReach {
		const int32_t cheb = std::max(std::abs(static_cast<int32_t>(at.x) - static_cast<int32_t>(first.x)),
			std::abs(static_cast<int32_t>(at.y) - static_cast<int32_t>(first.y)));
		if (first.z != at.z) {
			cost = -1;
			return RecReach::UNREACH;
		}
		if (!reach) {
			cost = cheb;
			return RecReach::LEGACY;
		}
		if (const int32_t st = reach->stepsTo(first); st >= 0) {
			cost = st;
			return RecReach::WALK;
		}
		if (myComp >= 0 && compOf(first) == myComp) {
			cost = RECOVERY_COMP_RANK + cheb;
			return RecReach::COMP;
		}
		cost = -1;
		return RecReach::UNREACH;
	};
	auto reachName = [](RecReach r) {
		switch (r) {
			case RecReach::WALK: return "walk";
			case RecReach::COMP: return "comp";
			case RecReach::LEGACY: return "legacy";
			default: return "unreach";
		}
	};

	// A candidate = a waypoint of a script at the bot's z within PATH_MAX_DIST, and the waypoint its
	// recovery route would start at: patrol[i] (then travel_from), travel_from[i] (forward from the
	// match -- what a patrol match already does), or, for a travel_to match, travel_from[0].
	enum class RecFrom : uint8_t { PATROL, FROM, TO };
	struct RecPick {
		const HuntScript* script = nullptr;
		RecFrom from = RecFrom::PATROL;
		size_t idx = 0;
		int32_t cheb = INT32_MAX; // to the matched waypoint (the old ranking key, and the PATH_MAX_DIST gate)
		int64_t cost = INT64_MAX; // #247 ranking key
		RecReach reach = RecReach::UNREACH;
		Position first {};
	};
	RecPick best, old; // old = what the pre-#247 Chebyshev rule picks, for [RECOVERY_PICK] old=
	uint32_t cands = 0, unreach = 0;

	auto searchScript = [&](const HuntScript& script, bool isTier1) {
		if (script.travelFromWaypoints.empty()) return;
		// #336: a script whose town has no bot data ends its travel_from there, so it is no way home.
		// 'Dawnport 0-8' (town 2) is the only one: a bot stranded on Dawnport was handed it as its
		// "route home" ([RECOVERY_PICK] pick=8), walked it back to Dawnport and was stranded again.
		if (!cityPOIs_.empty() && !isServiceableTown(script.townId)) return;
		const bool scriptIsQuest = script.isQuest || script.scriptCategory == "quest";
		// Quests are shared under a cooldown, not reserved (see tryStartHunt), so the
		// reservation map says nothing about whether another bot is running one.
		if (!scriptIsQuest) {
			// Skip if another bot already has this script reserved
			auto ahIt = activeHunts_.find(script.id);
			if (ahIt != activeHunts_.end() && ahIt->second != bot.guid) return;
		}
		// Never recovery-route into (and re-reserve) a player-claimed spawn (B1)
		if (isScriptPlayerClaimed(script.id, script.spawnGroup)) return;
		// 1-bot-per-spawnGroup: a sibling script may hold the physical-spawn lock (B3 — was missing here)
		if (!script.spawnGroup.empty()) {
			auto sgIt = activeSpawnGroups_.find(script.spawnGroup);
			if (sgIt != activeSpawnGroups_.end() && sgIt->second != bot.guid) return;
		}
		// Never regress the bot's own route. On Tier 1 the bot is standing somewhere along a
		// route it is already running, so a nearest-tile match BEHIND its cursor rewinds it.
		// That is the reported failure: the bot stood on patrolWaypoints[0], nearest-tile
		// picked index 0, and the "route home" replayed the entire 122-waypoint quest
		// including its teleport. Recovery means finish forward and walk home, not restart.
		// Tier 2 indexes a different script's array, so the clamp must not apply there.
		const size_t idxFloor = (isTier1 && script.id == bot.huntScriptId)
			? std::min(bot.huntWaypointIdx, script.patrolWaypoints.size())
			: 0;

		auto consider = [&](RecFrom from, size_t i, const Position& wp) {
			if (wp.z != at.z) return;
			const int32_t d = std::max(
				std::abs(static_cast<int32_t>(at.x) - static_cast<int32_t>(wp.x)),
				std::abs(static_cast<int32_t>(at.y) - static_cast<int32_t>(wp.y)));
			if (d < old.cheb) {
				const Position oldFirst = from == RecFrom::PATROL ? wp : script.travelFromWaypoints.front().pos;
				old = RecPick { &script, from, i, d, 0, RecReach::UNREACH, oldFirst };
			}
			if (d > PATH_MAX_DIST) return;
			const Position first = from == RecFrom::TO ? script.travelFromWaypoints.front().pos : wp;
			int64_t cost = -1;
			const RecReach r = reachOf(first, cost);
			cands++;
			if (r == RecReach::UNREACH) {
				unreach++;
				return;
			}
			if (cost < best.cost || (cost == best.cost && d < best.cheb)) {
				best = RecPick { &script, from, i, d, cost, r, first };
			}
		};
		for (size_t i = idxFloor; i < script.patrolWaypoints.size(); i++) {
			consider(RecFrom::PATROL, i, script.patrolWaypoints[i].pos);
		}
		for (size_t i = 0; i < script.travelFromWaypoints.size(); i++) {
			consider(RecFrom::FROM, i, script.travelFromWaypoints[i].pos);
		}
		for (size_t i = 0; i < script.travelToWaypoints.size(); i++) {
			consider(RecFrom::TO, i, script.travelToWaypoints[i].pos);
		}
	};

	// Tier 1: Check active hunt script first
	if (bot.huntScriptId > 0) {
		for (const auto& script : huntScripts_) {
			if (script.id == bot.huntScriptId) {
				searchScript(script, /*isTier1=*/true);
				break;
			}
		}
	}

	// Tier 2: If no good match from active hunt, search ALL scripts.
	// Quests are excluded here: a bot looking for a way home should not be handed someone
	// else's linear walkthrough, whose teleports and levers it would fire from the middle.
	// Its OWN quest is still available via Tier 1, forward-clamped above.
	// (`old` replays the pre-#247 tier rule alongside: tier 2 when tier 1 had nothing within
	// PATH_MAX_DIST by Chebyshev.)
	const bool bestTier1 = best.script != nullptr;
	const bool oldTier1 = old.script && old.cheb <= PATH_MAX_DIST;
	if (!bestTier1 || !oldTier1) {
		const RecPick keepBest = best, keepOld = old;
		best = RecPick {};
		old = RecPick {};
		for (const auto& script : huntScripts_) {
			if (script.isQuest || script.scriptCategory == "quest") continue;
			searchScript(script, /*isTier1=*/false);
		}
		if (bestTier1) {
			best = keepBest; // tier 1 had a reachable route: the tier-2 pass only fed `old`
		}
		if (oldTier1) {
			old = keepOld;
		}
	}
	if (old.script && old.cheb <= PATH_MAX_DIST) {
		int64_t oc = -1;
		old.reach = reachOf(old.first, oc);
	} else {
		old.script = nullptr;
	}

	// One line per search, chosen or not -- the closed-loop signal for #247: reach= on the pick is
	// walk/comp (legacy when no graph is built), never unreach; oldReach= is what the Chebyshev rule
	// would have started the bot on.
	botlog::debug("[RECOVERY_PICK] bot='{}' at=({},{},{}) pick={} '{}' start={}#{} first=({},{},{}) cheb={} steps={} reach={} "
		"cands={} unreach={} old={} oldReach={} same={}",
		bot.name, at.x, at.y, at.z, best.script ? best.script->id : 0, best.script ? best.script->name : "",
		best.from == RecFrom::PATROL ? "patrol" : (best.from == RecFrom::FROM ? "from" : "to"), best.idx,
		best.first.x, best.first.y, best.first.z, best.script ? best.cheb : -1,
		best.script && best.reach == RecReach::WALK ? best.cost : -1, best.script ? reachName(best.reach) : "none",
		cands, unreach, old.script ? old.script->id : 0, old.script ? reachName(old.reach) : "none",
		(best.script == old.script && best.from == old.from && best.idx == old.idx) ? 1 : 0);

	if (!best.script) {
		return false; // No reachable route — caller falls back to teleport
	}
	const HuntScript* bestScript = best.script;
	const int32_t bestDist = best.cheb;
	const size_t bestPatrolIdx = best.from == RecFrom::PATROL ? best.idx : SIZE_MAX;
	const size_t bestFromIdx = best.from == RecFrom::FROM ? best.idx : 0;

	// Build recovery waypoint sequence: patrol[bestPatrolIdx..first discontinuity] +
	// travel_from[0..end].
	//
	// The truncation matters: handleActionWaypoint has no already-visited memory, so a
	// teleport, lever or levitate inside the copied span fires AGAIN on the way "home".
	// A gap between the patrol tail and travel_from[0] already exists structurally in this
	// function, so stopping early is no worse in shape — but it IS worse when the
	// discontinuity was the only way out of a cave, so this relies on doHuntLeaving now
	// handling result.aborted (temple + resupply + a nav-event row) instead of misreading it
	// as an arrival.
	bot.recoveryWaypoints.clear();
	if (bestPatrolIdx != SIZE_MAX) {
		for (size_t i = bestPatrolIdx; i < bestScript->patrolWaypoints.size(); i++) {
			const auto& wpt = bestScript->patrolWaypoints[i];
			if (i > bestPatrolIdx
				&& (botIsRouteDiscontinuity(wpt)
					|| wpt.type == WaypointType::LEVITATE_UP
					|| wpt.type == WaypointType::LEVITATE_DOWN)) {
				break;
			}
			bot.recoveryWaypoints.push_back(wpt);
		}
	}
	for (size_t i = bestFromIdx; i < bestScript->travelFromWaypoints.size(); i++) {
		bot.recoveryWaypoints.push_back(bestScript->travelFromWaypoints[i]);
	}

	// Set bot state to follow recovery waypoints via doHuntLeaving()
	const bool bestIsQuest = bestScript->isQuest || bestScript->scriptCategory == "quest";
	bot.huntScriptId = bestScript->id;
	logHuntAssign(bot, bestScript->id, "recovery=1");
	bot.huntStartTime = OTSYS_TIME(); // Reset safety timeout so doHunting() doesn't re-abort immediately
	// Reserve the script for recovery — prevents another bot from hunting it while we navigate
	// through. Quests are shared under a cooldown rather than reserved, so taking a
	// reservation here would block every other bot's recovery search on that quest for the
	// whole walk home.
	if (!bestIsQuest) {
		activeHunts_[bestScript->id] = bot.guid;
		if (!bestScript->spawnGroup.empty()) {
			activeSpawnGroups_[bestScript->spawnGroup] = bot.guid;
		}
	}
	bot.huntWaypointIdx = 0;
	bot.huntWaypointSkipCount = 0;
	bot.isRecoveryRoute = true;
	bot.state = BotAIState::HUNTING;
	beginHuntPhase(bot, HuntPhase::LEAVING);

	// Set bot.townId for navigation — do NOT call player->setTown() (preserve DB town for death respawn)
	bot.townId = bestScript->townId;
	auto town = g_game().map.towns.getTown(bestScript->townId);
	if (town) {
		auto nameIt = travelTownNames_.find(bestScript->townId);
		bot.townName = nameIt != travelTownNames_.end() ? nameIt->second : town->getName();
	}

	castLog(bot, fmt::format("RECOVERY: Using script {} ('{}') from patrol wp {}, dist={}, {} recovery wps",
		bestScript->id, bestScript->name,
		bestPatrolIdx != SIZE_MAX ? static_cast<int>(bestPatrolIdx) : -1,
		bestDist, bot.recoveryWaypoints.size()));
	return true;
}


// ============================================================================
// Tick frequency gating
// ============================================================================

bool BotEngine::isTickDue(const BotState& bot) const {
	// #feast-wins: a bot in a live feast round decides every tick (s_evFastTickUntil, bot_event.cpp ORCS_FEAST).
	if (!s_evFastTickUntil.empty()) {
		if (const auto f = s_evFastTickUntil.find(bot.guid); f != s_evFastTickUntil.end()) {
			if (OTSYS_TIME() < f->second) {
				return true;
			}
			s_evFastTickUntil.erase(f);
		}
	}
	switch (bot.state) {
		case BotAIState::COMBAT:
		case BotAIState::PK_ATTACK:
		case BotAIState::FLEEING:
			return (bot.tickCounter % TICK_FREQ_COMBAT) == 0;

		case BotAIState::HUNTING:
			if (bot.huntTargetId > 0) return (bot.tickCounter % TICK_FREQ_COMBAT) == 0;
			// Preparing/resupply at depot/shop — slower tick rate (no urgency)
			// At 200ms tick: %3 = 600ms (was %5 = 500ms at 100ms tick — close enough)
			if (bot.huntPhase == HuntPhase::PREPARING || bot.huntPhase == HuntPhase::RESUPPLYING)
				return (bot.tickCounter % 3) == 0;
			return (bot.tickCounter % TICK_FREQ_WALKING) == 0;

		case BotAIState::TRAVELING:
			return (bot.tickCounter % TICK_FREQ_WALKING) == 0;

		case BotAIState::PARTY: {
			auto player = bot.getPlayer();
			if (player && player->getAttackedCreature())
				return (bot.tickCounter % TICK_FREQ_COMBAT) == 0;
			return (bot.tickCounter % TICK_FREQ_WALKING) == 0;
		}

		case BotAIState::IDLE:
		case BotAIState::DWELLING: {
			// Holding a monster target in IDLE/DWELLING means the shore self-defense of a fishing
			// run — it fights inside DWELLING because leaving it destroys the run. Give that the
			// same 600ms cadence a hunt fight gets; 1s makes a bot look like it is reacting late.
			if (bot.huntTargetId > 0) {
				return (bot.tickCounter % TICK_FREQ_COMBAT) == 0;
			}
			auto player = bot.getPlayer();
			if (player && (!player->listWalkDir.empty() || bot.followingCityRoute)) {
				return (bot.tickCounter % TICK_FREQ_WALKING) == 0;
			}
			// ~1s for idle bots (fast enough to detect attacks promptly)
			return (bot.tickCounter % TICK_FREQ_IDLE_SCAN) == 0;
		}

		default:
			return (bot.tickCounter % TICK_FREQ_IDLE) == 0;
	}
}

bool BotEngine::isBotPzLocked(const BotState& bot) const {
	return bot.lastPvpAttackTime > 0 && (OTSYS_TIME() - bot.lastPvpAttackTime < PZ_LOCK_DURATION * 1000);
}

// ============================================================================
// Autonomous Activity Reroll
// ============================================================================

// ============================================================================
// BOT_ACTIVITY_PCT helpers
// ============================================================================

// The short dwell a bot takes when the bin it rolled is ineligible or its attempt failed.
//
// This is THE mechanism that makes the percentages true. Previously a failed HUNT attempt fell
// through into PARTY and then into the untested TRAVEL tail, so travel silently collected every
// other bin's failures: config said 25, the ladder implemented 15, and the bots travelled 46.5%.
// Now a failure costs a few seconds of standing still and a fresh roll, which shows up honestly
// as dwell time in the telemetry instead of as a hidden bias toward one activity.
//
// Deliberately uses its OWN short range rather than botDwellRerollMin/MaxSec: HUNT and PARTY are
// both finite reservations (221 hunt scripts held 2-3h; a party cap of botPartyMaxPct of the
// population) so their attempts fail routinely, and borrowing the long CHOSEN-dwell range would
// convert that routine failure into minutes of idling per bot.
void BotEngine::rerollFallbackDwell(BotState& bot, const char* reason) {
	auto& cm = g_configManager();
	int32_t lo = static_cast<int32_t>(cm.getNumber(BOT_ACTIVITY_FALLBACK_DWELL_MIN_SEC));
	int32_t hi = static_cast<int32_t>(cm.getNumber(BOT_ACTIVITY_FALLBACK_DWELL_MAX_SEC));
	if (lo < 1) lo = 1;
	if (hi < lo) hi = lo;
	// #171: a fallback dwell never parks the bot outside PZ with a hostile monster in view. The POI
	// bin's own failure ("poi_none") is excluded: selectNextPOI just returned nothing.
	// #71: nor out in the field when ambient bots stay in cities (a hunt just ended there).
	if (std::string_view(reason) != "poi_none" && (avoidUnsafeDwell(bot, reason) || avoidOutsideCityDwell(bot, reason))) {
		return;
	}
	const int32_t secs = uniform_random(lo, hi);
	bot.dwellUntil = OTSYS_TIME() + static_cast<int64_t>(secs) * 1000;
	bot.state = BotAIState::DWELLING;
	castLog(bot, fmt::format("REROLL: {} -- fallback dwell {}s", reason, secs));
}

// TABLE A validation. Logs and carries on; it neither rescales nor refuses to boot.
//
// Rescaling was rejected deliberately: it would run a distribution the operator never wrote,
// which is the exact class of "the number does not mean what it says" defect this whole feature
// exists to remove. Refusing to boot was rejected too -- a server that will not start because a
// percentage is 99 is worse than one that starts and complains. So: keep the numbers as written,
// make the roll honest about its own total, and make the breakage impossible to miss.
void BotEngine::validateActivityTable(int32_t d, int32_t p, int32_t h, int32_t pa, int32_t t) {
	const int32_t sum = d + p + h + pa + t;
	if (sum == s_actTableSum && (sum == 100) == s_actTableValid) return;  // unchanged since last check
	s_actTableSum = sum;
	s_actTableValid = (sum == 100);
	if (!s_actTableValid) {
		botlog::error("[BotEngine] BOT_ACTIVITY_PCT TABLE A INVALID: botActivityDwell={} + botActivityPoi={} "
			"+ botActivityHunt={} + botActivityParty={} + botActivityTravel={} = {} (must be 100, off by {:+d}). "
			"Values are used AS WRITTEN -- shares are out of {}, not 100. Fix config.lua and run "
			"'/cavebot _global reloadconfig'.",
			d, p, h, pa, t, sum, sum - 100, sum);
	} else {
		botlog::debug("[BotEngine] BOT_ACTIVITY_PCT TABLE A ok: {}/{}/{}/{}/{} = 100 "
			"(dwell/poi/hunt/party/travel)", d, p, h, pa, t);
	}
}

// TABLE B validation. Same contract as TABLE A. Note the sum is checked against the CONFIGURED
// nine rows, not against any one town's candidate pool: selectNextPOI rolls over whatever the
// town actually has, and coverage is uneven by design (19 depots, 14 stones, 9 boats, 1 shop),
// so a per-town sum of 100 is not achievable and is not the invariant being asserted here.
void BotEngine::validatePoiTable() {
	auto& c = livenessCfg_;
	const int32_t sum = c.poiWeightDepot + c.poiWeightDepotOutside + c.poiWeightTemple
		+ c.poiWeightBoat + c.poiWeightShop + c.poiWeightNpc + c.poiWeightWater
		+ c.poiWeightHouse + c.poiWeightAdvStone
		+ c.poiWeightRewardShrine + c.poiWeightImbuingShrine;
	if (sum == s_poiTableSum && (sum == 100) == s_poiTableValid) return;
	s_poiTableSum = sum;
	s_poiTableValid = (sum == 100);
	if (!s_poiTableValid) {
		botlog::error("[BotEngine] BOT_ACTIVITY_PCT TABLE B INVALID: depot={} depotOutside={} "
			"temple={} boat={} shop={} npc={} water={} house={} advStone={} rewardShrine={} "
			"imbuingShrine={} = {} (must be 100, off by {:+d}). Fix config.lua and run "
			"'/cavebot _global reloadconfig'.",
			c.poiWeightDepot, c.poiWeightDepotOutside, c.poiWeightTemple, c.poiWeightBoat,
			c.poiWeightShop, c.poiWeightNpc, c.poiWeightWater, c.poiWeightHouse,
			c.poiWeightAdvStone, c.poiWeightRewardShrine, c.poiWeightImbuingShrine,
			sum, sum - 100);
	} else {
		botlog::debug("[BotEngine] BOT_ACTIVITY_PCT TABLE B ok: sum = 100");
	}
}

// `/cavebot activity` -- the two tables as CONFIGURED and as REALISED.
//
// This exists because a percentage is what a bot ATTEMPTS, and HUNT and PARTY are finite pools
// (221 hunt scripts held 2-3h each; a party cap of botPartyMaxPct of the population) whose
// attempts routinely fail. Nominal and realised therefore differ legitimately. Showing both,
// with the failures named, is what keeps the numbers honest -- the old design hid the same gap
// by quietly routing every failure into TRAVEL.
//
// Composed POI shares are computed HERE and never written into config.lua comments: they change
// whenever either table is edited, and stale derived arithmetic in comments is precisely the
// failure mode this feature replaced.
std::string BotEngine::activityReport() const {
	auto& cm = g_configManager();
	const int32_t a[5] = {
		static_cast<int32_t>(cm.getNumber(BOT_ACTIVITY_DWELL)),
		static_cast<int32_t>(cm.getNumber(BOT_ACTIVITY_POI)),
		static_cast<int32_t>(cm.getNumber(BOT_ACTIVITY_HUNT)),
		static_cast<int32_t>(cm.getNumber(BOT_ACTIVITY_PARTY)),
		static_cast<int32_t>(cm.getNumber(BOT_ACTIVITY_TRAVEL)),
	};
	static const char* an[5] = { "dwell", "poi", "hunt", "party", "travel" };
	const int32_t aSum = a[0] + a[1] + a[2] + a[3] + a[4];

	const auto& c = livenessCfg_;
	const int32_t b[11] = { c.poiWeightDepot, c.poiWeightDepotOutside, c.poiWeightTemple,
		c.poiWeightBoat, c.poiWeightShop, c.poiWeightNpc, c.poiWeightWater,
		c.poiWeightHouse, c.poiWeightAdvStone, c.poiWeightRewardShrine,
		c.poiWeightImbuingShrine };
	static const char* bn[11] = { "depot", "depotOutside", "temple", "boat", "shop", "npc",
		"water", "house", "advStone", "rewardShrine", "imbuingShrine" };
	int32_t bSum = 0;
	for (int32_t v : b) bSum += v;

	// Awake vs hibernated is not cosmetic: tryStartCityWalk needs a live Player, and the
	// npc/water/house/shrine POI candidates are awake-only, so the two populations genuinely run
	// different effective tables.
	size_t awake = 0, hib = 0;
	for (const auto& bot : bots_) {
		if (!bot.active) continue;
		if (bot.hibernated) hib++; else awake++;
	}

	std::string out = "[ACTIVITY] BOT_ACTIVITY_PCT\n";
	out += fmt::format("  population: {} awake, {} hibernated\n", awake, hib);
	out += fmt::format("  TABLE A (activity) sum={}{}\n", aSum,
		aSum == 100 ? "" : "   *** INVALID -- must be 100; values are used AS WRITTEN ***");
	for (int i = 0; i < 5; i++) {
		out += fmt::format("    {:<14} {:>3}\n", an[i], a[i]);
	}
	out += fmt::format("  TABLE B (POI destination) sum={}{}\n", bSum,
		bSum == 100 ? "" : "   *** INVALID -- must be 100; values are used AS WRITTEN ***");
	// std::size(b), not a literal: the literal 9 survived the two shrine rows being added to the
	// array and silently printed a nine-row table under an eleven-row sum, which reads as a table
	// that does not add up. Deriving the bound from the array means the next row added cannot
	// reintroduce that.
	for (size_t i = 0; i < std::size(b); i++) {
		const double composed = (aSum > 0 && bSum > 0)
			? (static_cast<double>(a[1]) / aSum) * (static_cast<double>(b[i]) / bSum) * 100.0
			: 0.0;
		out += fmt::format("    {:<14} {:>3}   (= {:.1f}% of all activity)\n", bn[i], b[i], composed);
	}
	out += "  NOTE: TABLE B is rolled over whatever the bot's CURRENT TOWN has. All 19 towns have\n"
	       "  a depot and temple, 14 an adventurer's stone, 9 a boat, 1 a shop -- so a row's real\n"
	       "  per-town share differs from its number, and hibernated bots cannot reach npc/water/\n"
	       "  house/rewardShrine/imbuingShrine at all.\n";

	const int32_t h[5] = { c.houseIdlePct, c.houseHirelingPct, c.houseDummyPct, c.houseLockerPct,
		c.houseShrinePct };
	static const char* hn[5] = { "idle", "hireling", "dummy", "locker", "shrine" };
	int32_t hSum = 0;
	for (int32_t v : h) hSum += v;
	out += fmt::format("  TABLE C (inside a house) sum={}{}\n", hSum,
		hSum == 100 ? "" : "   *** INVALID -- must be 100; values are used AS WRITTEN ***");
	for (size_t i = 0; i < std::size(h); i++) {
		out += fmt::format("    {:<14} {:>3}\n", hn[i], h[i]);
	}
	out += "  NOTE: TABLE C is rolled over what each HOUSE has. Most houses have no training\n"
	       "  dummy and no hireling, so idle's realised share runs well above its number.\n";

	uint64_t tot = 0;
	for (uint64_t v : s_actCum) tot += v;
	if (tot == 0) {
		out += "  REALISED since load: no rerolls yet\n";
		return out;
	}
	out += fmt::format("  REALISED since load ({} rerolls):\n", tot);
	static const char* on[11] = { "dwell", "poi", "poiFail", "hunt", "huntFail", "party",
		"partyFail", "travel", "cityWalk", "travelFail", "roundTail" };
	for (int i = 0; i < 11; i++) {
		if (s_actCum[i] == 0) continue;
		out += fmt::format("    {:<14} {:>7}  {:>5.1f}%\n", on[i], s_actCum[i],
			100.0 * static_cast<double>(s_actCum[i]) / static_cast<double>(tot));
	}
	out += "  NOTE: the *Fail rows are attempts that found no free hunt script, were refused by\n"
	       "  the party cap, or had nowhere to travel. Each became a SHORT DWELL and a fresh roll,\n"
	       "  never another activity -- which is why nominal and realised differ with no hidden\n"
	       "  bias toward any one bin.\n";
	return out;
}

// TABLE C validation. Same contract as A and B.
void BotEngine::validateHouseTable() {
	auto& c = livenessCfg_;
	const int32_t sum = c.houseIdlePct + c.houseHirelingPct + c.houseDummyPct + c.houseLockerPct
		+ c.houseShrinePct;
	if (sum == s_houseTableSum && (sum == 100) == s_houseTableValid) return;
	s_houseTableSum = sum;
	s_houseTableValid = (sum == 100);
	if (!s_houseTableValid) {
		botlog::error("[BotEngine] BOT_ACTIVITY_PCT TABLE C INVALID: botHouseIdle={} "
			"botHouseHireling={} botHouseDummy={} botHouseLocker={} botHouseShrine={} = {} (must be "
			"100, off by {:+d}). Fix config.lua and run '/cavebot _global reloadconfig'.",
			c.houseIdlePct, c.houseHirelingPct, c.houseDummyPct, c.houseLockerPct, c.houseShrinePct,
			sum, sum - 100);
	} else {
		botlog::debug("[BotEngine] BOT_ACTIVITY_PCT TABLE C ok: sum = 100");
	}
}

std::string BotEngine::activityTableStatusSuffix() const {
	if (s_actTableValid && s_poiTableValid && s_houseTableValid) return "";
	std::string out;
	if (!s_actTableValid) out += fmt::format(" -- TABLE A INVALID (sum={}, must be 100)", s_actTableSum);
	if (!s_poiTableValid) out += fmt::format(" -- TABLE B INVALID (sum={}, must be 100)", s_poiTableSum);
	if (!s_houseTableValid) out += fmt::format(" -- TABLE C INVALID (sum={}, must be 100)", s_houseTableSum);
	return out;
}

// The POI bin's walk set-up, shared with avoidUnsafeDwell (#171) so a dwell refused for safety
// starts exactly the walk the POI bin would have.
void BotEngine::beginPoiWalk(BotState& bot, const BotPOI* poi) {
	// #492: a hibernated bot that won the house POI has no body to walk in with (the virtual walker
	// ignores doors and never runs the arrival handler): it arrives at once, DWELLING on the
	// claimed tile, and no POI walk starts.
	if (bot.hibernated && poi->type == POIType::HOUSE && isHouseVisiting(bot.guid)) {
		if (!virtualHouseArrive(bot, "reroll")) {
			endHouseVisit(bot.guid, "virtual_arrive_fail");
			s_houseExitPlanner.erase(bot.guid);
			bot.hasWalkTarget = false;
			bot.currentPOI = nullptr;
		}
		return;
	}
	const char* routeName = poiTypeToRouteName(poi->type);
	bot.walkTarget = poi->pos;
	bot.hasWalkTarget = true;
	// Seam 2 of 2 into the scoped route planner. Claimed HERE rather than in
	// selectNextPOI, where the NPC visit is decided: this is the only place walkTarget is
	// actually assigned, so the claim and the target can never disagree. One weighted
	// choice per reroll interval, and the whole NPC block is gated on botNpcVisitPct,
	// which ships at 0 — that rarity is what stands in for a rate limit.
	// A HOUSE target is inside a building, behind a door the generic walker cannot open,
	// so it needs the planner for the same reason the other two do.
	if (poi->type == POIType::NPC || poi->type == POIType::WATER
		|| poi->type == POIType::HOUSE
		|| poi->type == POIType::REWARD_SHRINE
		|| poi->type == POIType::IMBUING_SHRINE) {
		s_plannerWalk[bot.guid] = bot.walkTarget;
	}
	// The walk OUT of a house, claimed exactly once. endHouseVisit set this flag; consume
	// it here whatever the roll produced, so it can never survive into an unrelated
	// activity several rerolls later and hand the planner a target that has nothing to do
	// with a house. Leaving needs the same door handling that got the bot in.
	// #492: consumed by a hibernated bot too (the activation flag below may outlive the body), but
	// the planner is a live-walk tool and is not armed for the virtual walker.
	if (s_houseExitPlanner.erase(bot.guid) > 0 && !bot.hibernated) {
		s_plannerWalk[bot.guid] = bot.walkTarget;
	}
	bot.currentPOI = poi;
	bot.pathFailCount = 0;
	bot.followingCityRoute = false;
	// Clear FIRST: the assignment below only fires for a non-empty route name, so a POI
	// type with no city route (WATER — a shoreline has none) would otherwise inherit the
	// previous walk's destination and attempt a bogus city-route lookup for it.
	bot.pendingNavDest.clear();
	if (routeName[0] != '\0') {
		bot.pendingNavDest = routeName;
	}
}

// #480: idle-stuck safety net. An IDLE bot normally rerolls every BOT_ACTIVITY_REROLL_COOLDOWN_SEC; one
// that has gone IDLE_STUCK_MS without a reroll is wedged on a flag nothing will clear (the live case:
// an orphan pendingNavDest kept doActivityReroll's busy guard shut for 3h40m). Name every blocker
// that is set, clear the walk/route/depot/visit state, and force the reroll. Shared by the live
// doIdle and the virtual virtualAdvanceIdle. The legitimate long holders are exempt: a debug pin,
// `stop`, a party assembly, an ambient roam session and a real PZ lock (handlePzRoam owns that).
// Acceptance: 0 `[IDLE_STUCK]` lines in a 6 h window (each one is a new leak site to fix).
namespace {
	constexpr int64_t IDLE_STUCK_MS = 15 * 60 * 1000;
	constexpr int64_t IDLE_WATCH_GAP_MS = 90 * 1000;
}

bool BotEngine::checkIdleStuck(BotState& bot) {
	const int64_t now = OTSYS_TIME();
	IdleWatch& w = s_idleWatch[bot.guid];
	if (w.lastSeenMs == 0 || now - w.lastSeenMs > IDLE_WATCH_GAP_MS) {
		w.sinceMs = now; // a new IDLE stretch (the bot was in another state, or this is its first IDLE tick)
	}
	w.lastSeenMs = now;
	// crystal #75: an event run holds IDLE between its actions (exempt below), so its IDLE stretch must
	// start when the run ends. Before, the watch kept counting through the run and fired in the very
	// tick a run ended (IDLE_STUCK idleSec=966-1021 right after an `abort`), forcing a reroll that
	// re-joined the same event at once (scale wave 2026-12-15: 20/15/16 per arm).
	if (ownedByRun(bot.guid)) {
		w.sinceMs = now;
		return false;
	}
	if (now - w.sinceMs < IDLE_STUCK_MS) return false;

	// Legitimate long holders: not stuck. Re-evaluated every tick, logged never.
	if (s_debugPinned.count(bot.guid) || s_rvMember.count(bot.guid) || isRoamingActive(bot.guid)
	    || ownedByRun(bot.guid) // an event run or a boss raid holds IDLE between actions
	    || bot.stopCooldownUntil > now
	    || (bot.isPartyHuntLeader && bot.partyHuntId > 0 && assemblyActiveForPartyHunt(bot.partyHuntId))) {
		return false;
	}
	auto player = bot.getPlayer();
	if (player && player->isPzLocked()) return false;

	// Name what was set. Short keys; only the ones that are set are printed.
	std::string why;
	auto add = [&why](std::string_view s) {
		if (!why.empty()) why += ',';
		why += s;
	};
	if (bot.hasWalkTarget) add("walk");
	if (bot.followingCityRoute) add("route");
	if (!bot.pendingNavDest.empty()) add(fmt::format("nav:{}", bot.pendingNavDest));
	if (bot.hasDepotTarget) add("depotWalk");
	if (s_depotLockerRerollTime.count(bot.guid)) add("lockerWait");
	if (s_depotDwellWalkTarget.count(bot.guid)) add("dwellWalk");
	if (s_returnPos.count(bot.guid)) add("returnWalk");
	if (isHouseVisiting(bot.guid)) add("house");
	if (isShrineVisiting(bot.guid)) add("shrine");
	if (isFishing(bot.guid)) add("fishing");
	if (bot.huntScriptId > 0) add(fmt::format("hunt:{}", bot.huntScriptId));
	if (bot.travelDestTownId > 0) add(fmt::format("travel:{}", bot.travelDestTownId));
	if (bot.fcState != FloorChangeState::NONE) add("fc");
	if (player && !player->listWalkDir.empty()) add(fmt::format("walkQ:{}", player->listWalkDir.size()));
	if (bot.nextRerollTime > now) add(fmt::format("rerollIn:{}s", (bot.nextRerollTime - now) / 1000));
	if (why.empty()) add("none");

	const int64_t idleSec = (now - w.sinceMs) / 1000;
	const uint32_t streak = w.streak + 1;
	s_idleStuckFired++;

	// Clear every IDLE blocker. Each line mirrors an existing teardown (stale-walk guard, giveup).
	bot.hasWalkTarget = false;
	bot.pendingNavDest.clear();
	bot.followingCityRoute = false;
	bot.cityRouteWps.clear();
	bot.cityRouteIdx = 0;
	bot.currentPOI = nullptr;
	bot.pathFailCount = 0;
	bot.hasDepotTarget = false;
	s_depotLockerRerollTime.erase(bot.guid);
	s_depotDwellWalkTarget.erase(bot.guid);
	s_depotDwellWalkFails.erase(bot.guid);
	s_returnPos.erase(bot.guid);
	s_returnStartTime.erase(bot.guid);
	s_walkTargetTimer.erase(bot.guid);
	clearFishingRun(bot.guid); // superset of clearPlannerWalk
	endHouseVisit(bot.guid, "idle_stuck");
	endShrineVisit(bot.guid, "idle_stuck");
	if (player && !player->listWalkDir.empty()) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	bot.nextRerollTime = 0;

	doActivityReroll(bot); // resets the watch (sinceMs = now, streak = 0) when it rolls
	w.sinceMs = now;       // ...and if it somehow did not, the next check is another full window away
	w.streak = streak;
	const char* action = bot.state == BotAIState::IDLE
		? (bot.hasWalkTarget || bot.followingCityRoute ? "walk" : "idle")
		: botStateName(bot.state);
	botlog::debug("[IDLE_STUCK] bot='{}' guid={} idleSec={} hib={} streak={} pos=({},{},{}) town={} why={} -> action=reroll result={}",
		bot.name, bot.guid, idleSec, bot.hibernated ? 1 : 0, streak, bot.currentPos.x, bot.currentPos.y,
		bot.currentPos.z, bot.townId, why, action);
	castLogError(bot, fmt::format("IDLE_STUCK: {}s without a reroll ({}) -- forced a reroll: {}", idleSec, why, action));
	return true;
}

void BotEngine::doActivityReroll(BotState& bot) {
	// BOT_PARTY_INVITE_RENDEZVOUS trap #3 — a bot that is assembling for a party must never
	// reroll. This function is not passive: for an IDLE/DWELLING bot holding a huntScriptId it
	// ERASES the activeHunts_/activeSpawnGroups_ reservation and clears the field (the
	// "stale state" branch below), and it is also the only IDLE path into startTravel. Either
	// would sabotage an assembly in progress — a member winding down would have its reservation
	// stripped mid-teardown, or be sent off to another town instead of to its leader.
	if (s_rvMember.count(bot.guid) > 0) return;
	// BOT_AMBIENT_ROAM. A roamer is driven by tickRoamWalk/tickRoamSession and must never be
	// handed an unrelated activity mid-session. Until now it was kept out only ACCIDENTALLY, by
	// the busy guard below happening to see hasWalkTarget/dwellUntil set -- and that accident does
	// not cover a SUSPENDED session, which is neither walking nor dwelling. Guard it explicitly.
	// Deliberately `!suspended`: a permanently-suspended session (roamSessionInvariantsHold fails
	// for e.g. a quest bot) would otherwise freeze this bot's rerolls with nothing to break the
	// tie except eventual hibernation.
	if (isRoamingActive(bot.guid)) return;
	// Seasonal events (bot_event.cpp): a bot on an event run is driven by tickEventRun /
	// virtualTickEventRun until LEAVE ends the run; the strategy's multiplier switches the roll off.
	if (ownedByRun(bot.guid)) return;
	// ...and neither must a BOT_LED leader that is HOLDING at the anchor while its members
	// converge. It sits IDLE with a reserved huntScriptId, which is exactly what the stale-
	// state branch below erases from activeHunts_ before sending it somewhere else.
	if (bot.isPartyHuntLeader && bot.partyHuntId > 0
	    && assemblyActiveForPartyHunt(bot.partyHuntId)) {
		return;
	}

	// Guard: respect reroll cooldown
	if (OTSYS_TIME() < bot.nextRerollTime) return;

	// #480: a city-route key with no walk behind it is an orphan, not "busy". pendingNavDest is only
	// ever consumed by the IDLE walk (doIdle's city-route block) or the virtual POI walk, and both run
	// only while hasWalkTarget is set -- so once a site clears the walk and forgets the key, nothing
	// consumes it and the guard below held the bot IDLE forever (3h40m live, Seromady in Feyrist:
	// tryHouseArrival's settle_timeout cleared the walk, not the key). Clear it here, for the live and
	// the virtual bot alike (virtualAdvanceIdle calls this function too). Acceptance: rare and
	// self-healing; each one names its dest so a new leak site can be found.
	if (!bot.hasWalkTarget && !bot.followingCityRoute && !bot.pendingNavDest.empty()) {
		s_rerollOrphanNav++;
		botlog::debug("[REROLL_ORPHAN] bot='{}' guid={} dest='{}' state={} hib={} pos=({},{},{}) -> cleared",
			bot.name, bot.guid, bot.pendingNavDest, botStateName(bot.state), bot.hibernated ? 1 : 0,
			bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
		bot.pendingNavDest.clear();
	}
	// Guard: don't reroll if busy
	if (bot.hasWalkTarget || bot.followingCityRoute || !bot.pendingNavDest.empty()) return;
	if (bot.huntScriptId > 0 || bot.travelDestTownId > 0) {
		// Safety: if bot is IDLE/DWELLING with stale hunt/travel state, clear it
		if (bot.state == BotAIState::IDLE || bot.state == BotAIState::DWELLING) {
			castLogError(bot, fmt::format("REROLL: Clearing stale state (hunt={}, travel={})",
				bot.huntScriptId, bot.travelDestTownId));
			if (bot.huntScriptId > 0) {
				activeHunts_.erase(bot.huntScriptId);
				for (auto& s : huntScripts_) {
					if (s.id == bot.huntScriptId && !s.spawnGroup.empty()) {
						activeSpawnGroups_.erase(s.spawnGroup);
						break;
					}
				}
			}
			bot.huntScriptId = 0;
			bot.huntKillCount = 0;
			bot.huntPhase = HuntPhase::PREPARING;
			bot.huntWaypointIdx = 0;
			bot.huntWaypointSkipCount = 0;
			bot.huntIgnoredMonsters.clear();
			bot.travelDestTownId = 0;
			bot.travelPhase.clear();
		} else {
			return; // legitimately busy
		}
	}
	if (bot.stopCooldownUntil > OTSYS_TIME()) return;
	// BOT_LIVENESS_PACK Phase C.5: new activity == new route, so reset BOTH per-route mid-walk
	// pause counters (unobserved + observed). Hard caps are enforced again from scratch for the
	// upcoming walk. This sits ABOVE the pin check on purpose (#120): a pinned bot never gets
	// past it, so with the reset below it every pinned bot exhausted its caps once (8 observed +
	// 3 unobserved pauses) and then never paused again for the whole debug session. Reaching
	// this point means the bot is idle with no walk, route or task -- the previous route is over
	// for pinned and unpinned bots alike.
	bot.pausesThisRoute = 0;
	bot.pausesThisRouteObserved = 0;
	// Debug-pinned bots never self-assign work. Debug mode exists to observe ONE bot doing
	// exactly what the operator asked; an activity reroll mid-observation silently replaces
	// the thing under test (a manual `goto` would be overwritten by a hunt/POI pick).
	// Unlike `stop`, this does not expire.
	if (s_debugPinned.count(bot.guid)) return;

	// #171: a bot rerolling with no usable town (data-less townId, or standing hundreds of tiles
	// from every serviceable temple -- e.g. a virtual party hunt dissolved in a Ferumbras-seal
	// spawn and left its supports there) is brought home BEFORE the roll. Without this every bin
	// fails (poi_none / travel_none / no free hunt) and the bot dwells in the spawn indefinitely.
	// Shared by the live tick and the virtual twin (virtualAdvanceIdle calls this function).
	if (recoverStrandedBot(bot, "reroll")) {
		bot.nextRerollTime = OTSYS_TIME() + 5000;
		return;
	}

	// Reset stuck-loop counters on reroll
	s_fcConsecutiveFailures.erase(bot.guid);
	clearDepotBlacklist(bot.guid);

	// Seasonal events (bot_event.cpp): while one of the core's events runs, an
	// eligible bot goes there with botEventJoinChancePct per roll, up to the per-event cap. Ahead of
	// TABLE A so the table's own percentages stay what config.lua says for every other roll. Live
	// and virtual alike (virtualAdvanceIdle calls this function): a hibernated bot travels with the
	// virtual sim and waits at the site.
	// Not counted in s_rerollTotal: the REROLL summary describes TABLE A only; joins are on the
	// [EVENT] 60s line (joins=).
	if (tryJoinEvent(bot)) {
		bot.activatedAt = 0;
		return;
	}

	// Bot is picking an activity — activation fallback no longer needed
	bot.activatedAt = 0;

	// Set next reroll cooldown (safety net — should not fire again unless activity fails)
	bot.nextRerollTime = OTSYS_TIME() + g_configManager().getNumber(BOT_ACTIVITY_REROLL_COOLDOWN_SEC) * 1000;
	s_rerollTotal++;
	// #480: a reroll that got this far ends the idle stretch checkIdleStuck measures.
	if (const auto iw = s_idleWatch.find(bot.guid); iw != s_idleWatch.end()) {
		iw->second.sinceMs = OTSYS_TIME();
		iw->second.streak = 0;
	}

	// (The per-route walk-pause counters were reset above the pin check -- see there.)

	// ==== BOT_ACTIVITY_PCT: TABLE A ====
	// Five real percentages summing to 100. Every bin is TESTED -- there is no residual
	// tail. The old ladder left TRAVEL untested, so it silently absorbed both the unspent
	// remainder AND every failed HUNT/PARTY attempt: config said 25, the ladder implemented
	// 15, and the bots travelled 46.5%. A bin that is ineligible or whose attempt fails now
	// takes the SHORT fallback dwell (see rerollFallbackDwell) and re-rolls fresh, so a
	// failure can never inflate a neighbour.
	auto& cm = g_configManager();
	int32_t wDwell  = static_cast<int32_t>(cm.getNumber(BOT_ACTIVITY_DWELL));
	int32_t wPoi    = static_cast<int32_t>(cm.getNumber(BOT_ACTIVITY_POI));
	int32_t wHunt   = static_cast<int32_t>(cm.getNumber(BOT_ACTIVITY_HUNT));
	int32_t wParty  = static_cast<int32_t>(cm.getNumber(BOT_ACTIVITY_PARTY));
	int32_t wTravel = static_cast<int32_t>(cm.getNumber(BOT_ACTIVITY_TRAVEL));
	validateActivityTable(wDwell, wPoi, wHunt, wParty, wTravel);

	// First reroll after activation/reload: bias AWAY from standing still, so a freshly
	// woken population does something visible instead of 500 bots idling in place. Takes
	// dwell's share off the table and gives it to POI -- the total stays 100, unlike the
	// old version which shrank dwell without shrinking the ceiling and thereby handed the
	// difference to the untested travel tail.
	if (bot.postActivationReroll) {
		const int32_t shed = std::max(0, wDwell - REROLL_IDLE_WEIGHT_POST_ACTIVATION);
		wDwell -= shed;
		wPoi   += shed;
		bot.postActivationReroll = false;
	}

	// Hunt cooldown is ELIGIBILITY, not a redistribution: zero the bin and let the roll run
	// over the smaller total. The old code moved half of hunt's weight into POI and the
	// other half into a variable that was never read.
	const bool huntOnCD = bot.huntCooldownUntil > OTSYS_TIME();
	if (huntOnCD) {
		wHunt = 0; wParty = 0;   // PARTY is gated on the SAME cooldown (see its bin below)
		s_rerollIneligHunt++; s_rerollIneligParty++;
	}

	// Player-proximity travel nudge: hibernated bots far from any anchor drift toward the
	// towns players are in. Expressed as "add to travel and grow the total" -- arithmetically
	// identical to the old ceiling-widening trick, but now every bin's share is computable
	// because the total is explicit rather than an implied 100+bonus denominator.
	// #303: measured to the anchors that may still attract this bot (-1 = none may: no nudge).
	if (livenessCfg_.proxEnabled && bot.hibernated && !currentAnchorPts_.empty()
		&& proxBiasCheb(currentAnchorPts_, bot.currentPos, bot.guid) > livenessCfg_.proxNearTiles) {
		wTravel += std::max(0, livenessCfg_.proxTravelCatBonus);
	}

	// PZ-blocked roaming: a genuinely pz-locked bot cannot enter the depot/temple/boat
	// protection zones that HUNT (depot prep) and TRAVEL (boat) walk into, so those bins are
	// ineligible and the roll runs over DWELL+POI only. Uses the REAL player->isPzLocked();
	// note selectNextPOI deliberately uses the ENGINE's 900s isBotPzLocked() window instead --
	// the two predicates are different on purpose and must not be unified.
	bool pzLocked = false;
	{ auto pl = bot.getPlayer(); pzLocked = pl && pl->isPzLocked(); }
	if (pzLocked) {
		if (wHunt > 0) s_rerollIneligHunt++;
		if (wParty > 0) s_rerollIneligParty++;
		s_rerollIneligPz++;
		wHunt = 0; wParty = 0; wTravel = 0;
		castLog(bot, "PZROAM: pz-locked -- reroll restricted to DWELL/POI (no hunt/travel into PZ)");
	}

	const int32_t total = std::max(1, wDwell + wPoi + wHunt + wParty + wTravel);
	const int roll = uniform_random(1, total);
	int cumulative = 0;

	// BOT_TEST_HARNESS: one `decide what=reroll` record per roll for a WATCHED bot, emitted on
	// whichever terminal path returns (they all call recordActOutcome first). Runs for live AND
	// hibernated bots — virtualAdvanceIdle drives this same function — so the virtual twin is
	// covered by the same hook. Unwatched: one mask load.
	s_audLastActOutcome = 0xFF;
	struct AudRerollScope {
		const BotState& b;
		int roll;
		int total;
		int w[5];
		bool huntCD;
		bool pz;
		bool armed;
		~AudRerollScope() {
			if (armed) {
				botAudReroll(b, roll, total, w, huntCD, pz, s_audLastActOutcome);
			}
		}
	} audReroll { bot, roll, total, { wDwell, wPoi, wHunt, wParty, wTravel }, huntOnCD, pzLocked,
		audFor(AUD_DECIDE, bot.guid) };
	// #40: the same roll into the bot's `why` ring, always (a fixed slot, no allocation). The outcome is
	// stamped on whichever terminal path returns; the hunt/POI pick below writes its own record first.
	struct WhyRerollScope {
		WhyRec* r;
		~WhyRerollScope() {
			if (r) r->outcome = s_audLastActOutcome;
		}
	} whyReroll { whyBegin(bot, WhyWhat::Reroll) };
	if (whyReroll.r) {
		const int32_t ws[5] = { wDwell, wPoi, wHunt, wParty, wTravel };
		for (size_t i = 0; i < 5; i++) {
			whyReroll.r->w[i] = static_cast<int16_t>(std::clamp<int32_t>(ws[i], INT16_MIN, INT16_MAX));
		}
		whyReroll.r->roll = static_cast<int16_t>(std::min(roll, static_cast<int>(INT16_MAX)));
		whyReroll.r->total = static_cast<int16_t>(std::min(total, static_cast<int32_t>(INT16_MAX)));
		whyReroll.r->huntCD = huntOnCD;
		whyReroll.r->pz = pzLocked;
	}

	// --- IDLE/DWELL ---
	cumulative += wDwell;
	if (roll <= cumulative) {
		// #171: never stand still outside PZ with a hostile monster in view -- walk to a POI.
		// #71: nor outside a city when ambient bots stay in cities.
		if (avoidUnsafeDwell(bot, "dwell") || avoidOutsideCityDwell(bot, "dwell")) {
			s_rerollPoi++; recordActOutcome(ActOutcome::Poi);
			return;
		}
		s_rerollDwell++; recordActOutcome(ActOutcome::Dwell);
		// A CHOSEN dwell uses the long configured range. Deliberately NOT the same range as the
		// fallback dwell after a failed attempt -- aliasing them would turn a saturated party cap
		// into minutes of standing still instead of seconds.
		int dwellTime = uniform_random(g_configManager().getNumber(BOT_DWELL_REROLL_MIN_SEC), g_configManager().getNumber(BOT_DWELL_REROLL_MAX_SEC));
		bot.dwellUntil = OTSYS_TIME() + dwellTime * 1000;
		bot.state = BotAIState::DWELLING;
		castLog(bot, fmt::format("REROLL: Dwelling for {}s (roll={}, bin=1-{} of {})",
			dwellTime, roll, wDwell, total));
		return;
	}

	// --- POI WALK ---
	cumulative += wPoi;
	if (roll <= cumulative) {
		BotCostScope costScope(BCB_POI); // #410: the pick (the _npc_visit approach resolve) + walk start
		auto poi = selectNextPOI(bot);
		if (poi) {
			s_rerollPoi++; recordActOutcome(ActOutcome::Poi);
			beginPoiWalk(bot, poi);
			castLog(bot, fmt::format("REROLL: Walking to {} ({},{},{}) (roll={})",
				poi->name, poi->pos.x, poi->pos.y, poi->pos.z, roll));
			return;
		}
		// No POI available -- fallback dwell, then a fresh roll.
		s_rerollPoiFail++; recordActOutcome(ActOutcome::PoiFail);
		rerollFallbackDwell(bot, "poi_none");
		return;
	}

	// --- HUNT ---
	cumulative += wHunt;
	if (roll <= cumulative) {
		auto player = bot.getPlayer();
		// Hibernated bots have no Player but cache level in BotState — needed for level filtering.
		int32_t level = player ? player->getLevel() : static_cast<int32_t>(bot.cachedLevel);
		if (bot.huntCooldownUntil > OTSYS_TIME()) {
			// Unreachable in practice: wHunt is zeroed above while the cooldown is live, so this
			// bin cannot be rolled. Kept as a belt-and-braces guard.
			castLog(bot, fmt::format("REROLL: Hunt on cooldown ({}s left)",
				(bot.huntCooldownUntil - OTSYS_TIME()) / 1000));
		} else if (tryStartHunt(bot)) {
			s_rerollHunt++; recordActOutcome(ActOutcome::Hunt);
			castLog(bot, fmt::format("REROLL: Starting hunt (roll={})", roll));
			return;
		} else if (bot.hibernated && virtualTryStartHunt(bot)) {
			// Live tryStartHunt requires a Player; for hibernated bots, fall through to the
			// virtual variant so they keep starting fresh hunts after completing prior ones.
			s_rerollHunt++; recordActOutcome(ActOutcome::Hunt);
			return;
		} else {
			// Count eligible vs reserved for diagnostic cast log
			s_rerollHuntFail++; recordActOutcome(ActOutcome::HuntFail);
			int eligible = 0, reserved = 0;
			std::string wantedCat = bot.isQuestBot ? "quest" : "hunt";
			for (const auto& s : huntScripts_) {
				if (!s.enabled || s.patrolWaypoints.empty()) continue;
				if (s.scriptCategory != wantedCat) continue;
				if (!huntVocMaskAllows(s.vocationMask, getBaseVocation(bot.vocationId))) continue; // #406, uncounted
				if (s.levelMin > 0 && level < static_cast<int32_t>(s.levelMin)) continue;
				if (s.levelMax > 0 && level > static_cast<int32_t>(s.levelMax)) continue;
				// Empty targetNames is allowed — bot attacks all monsters during PATROLLING
				eligible++;
				if (activeHunts_.count(s.id) || (!s.spawnGroup.empty() && activeSpawnGroups_.count(s.spawnGroup)) || isScriptPlayerClaimed(s.id, s.spawnGroup))
					reserved++; // include player-claimed scripts so "free=N" telemetry isn't overstated (NB6)
			}
			castLog(bot, fmt::format("REROLL: No hunt available (eligible={}, reserved={}, free={})",
				eligible, reserved, eligible - reserved));
			// #491: a high-level bot whose solo spawns are all taken looks for a TEAM hunt instead of
			// waiting (900-1200 had ~13 solo scripts, each held 84-91 % of the time). Same entry the party
			// bin uses (tryStartPartyHunt -> virtual twin for a hibernated bot), so the party-only endgame
			// scripts (gnomprona / soul war, min 2500 = an EK-led full party) are reachable from here too.
			// Party cap, cooldown and the strict test scope gate it exactly like the party bin.
			if (level >= HUNT_PARTY_FALLBACK_MIN_LEVEL && !bot.isQuestBot && eligible - reserved <= 0) {
				s_huntFallbackTry++;
				const bool strictBlocks = !s_wakeProximityOn && s_wakeProxStrict && bot.getPlayer() != nullptr;
				if (!strictBlocks && tryStartPartyHunt(bot)) {
					s_huntFallbackOk++;
					s_rerollHuntFail--; // one outcome per roll: this one ends as a party, not as a failed hunt
					s_rerollParty++; recordActOutcome(ActOutcome::Party);
					// The initiator may have lost the leader election, so read the script off the members.
					const auto phIt = s_botToPartyHunt.find(bot.guid);
					const uint32_t ph = phIt != s_botToPartyHunt.end() ? phIt->second : bot.partyHuntId;
					size_t members = 0;
					uint32_t scriptId = bot.huntScriptId;
					for (const auto& [g, id] : s_botToPartyHunt) {
						if (ph == 0 || id != ph) continue;
						members++;
						if (const auto gi = guidToIndex_.find(g); gi != guidToIndex_.end() && bots_[gi->second].huntScriptId != 0) {
							scriptId = bots_[gi->second].huntScriptId;
						}
					}
					botlog::debug("[HUNT_FALLBACK] bot='{}' lvl={} solo=full (eligible={} reserved={}) -> party script={} members={} "
						"totals try={} ok={}", bot.name, level, eligible, reserved, scriptId, members, s_huntFallbackTry,
						s_huntFallbackOk);
					castLog(bot, "REROLL: solo spawns full -> starting a PARTY HUNT");
					return;
				}
			}
		}
		// The hunt-script pool is a FINITE RESERVATION (221 scripts, one bot each, held 2-3h), so
		// this failure is routine rather than exceptional. Take the fallback dwell and return.
		// It used to fall through into PARTY and then TRAVEL, which is exactly where travel's
		// undeclared 31-point over-share came from.
		rerollFallbackDwell(bot, "hunt_unavailable");
		return;
	}

	// --- PARTY HUNT (ROUND2 B: ALL vocations — the leader is elected EK > RP > initiator) ---
	// The EK-only gate is gone: any vocation may now START a party hunt, and formation elects the
	// leader from the assembled roster. Weight is config-driven and funded from the hunt weight
	// (25 -> 13) so the unallocated travel tail keeps its share.
	{
		cumulative += wParty;
		if (roll <= cumulative) {
			bool onCooldown = bot.huntCooldownUntil > OTSYS_TIME();
			// #261 strict test scope: an AWAKE bot's live formation force-wakes up to 4 recruits,
			// which is exactly the awake growth strict mode exists to stop. A hibernated bot's
			// tryStartPartyHunt is the virtual path (nobody wakes) and is left alone.
			const bool strictBlocksParty = !s_wakeProximityOn && s_wakeProxStrict && bot.getPlayer() != nullptr;
			if (strictBlocksParty) s_wakeProx60s.strictParty++;
			if (!onCooldown && !strictBlocksParty && tryStartPartyHunt(bot)) {
				s_rerollParty++; recordActOutcome(ActOutcome::Party);
				castLog(bot, fmt::format("REROLL: Starting PARTY HUNT (roll={}, range={}-{})",
					roll, cumulative - wParty + 1, cumulative));
				return;
			}
			// Party hunt failed — fall through to travel. Log unconditionally so we can measure the
			// gap between bots hitting the window and parties forming. Vocation is logged so the
			// post-change miss-rate can be attributed per vocation.
			auto p = bot.getPlayer();
			botlog::debug("[BotEngine] PARTYHUNT-WINDOW: '{}' (voc={}) rolled into party window (roll={} range={}-{}) but did not form (onCooldown={}, hibernated={})",
				p ? p->getName() : bot.name, getBaseVocation(bot.vocationId), roll,
				cumulative - wParty + 1, cumulative,
				onCooldown, !p);
			// Same reasoning as HUNT: the party cap is a finite pool of bot-slots, so refusal is
			// the common case, not an error. Dwell rather than donating the share to TRAVEL.
			s_rerollPartyFail++; recordActOutcome(ActOutcome::PartyFail);
			rerollFallbackDwell(bot, "party_refused");
			return;
		}
	}

	// --- TRAVEL ---
	// Now a TESTED bin like every other. It used to be the untested tail, which is what let it
	// absorb the unspent remainder plus every HUNT and PARTY failure.
	cumulative += wTravel;
	if (roll <= cumulative) {
		// Split between a walking city route and a boat. NOTE: tryStartCityWalk needs a live
		// Player and returns false without one, so this split is structurally inert for
		// hibernated bots and the realised city-walk rate across the whole population is far
		// below the configured percentage. Documented on the key itself.
		if (uniform_random(1, 100) <= static_cast<int32_t>(cm.getNumber(BOT_TRAVEL_CITY_WALK_PCT))
			&& tryStartCityWalk(bot)) {
			s_rerollCityWalk++; recordActOutcome(ActOutcome::CityWalk);
			castLog(bot, fmt::format("REROLL: City walk (roll={}, range={}-{})", roll, cumulative - wTravel + 1, cumulative));
			return;
		}

		auto& dests = getTravelDestinations();
		auto destIt = dests.find(bot.townId);
		// #282: Feyrist's shrine takes the gem only once Threatened Dreams is done (gems.lua; bots get
		// that storage from FEYRIST_MIN_LEVEL, bot_storages.csv), so a lower bot does not roll it.
		std::vector<uint32_t> levelOk;
		if (destIt != dests.end()) {
			levelOk.reserve(destIt->second.size());
			for (const uint32_t d : destIt->second) {
				if (d != FEYRIST_TOWN_ID || bot.cachedLevel >= FEYRIST_MIN_LEVEL) {
					levelOk.push_back(d);
				}
			}
		}
		if (!levelOk.empty()) {
			auto& destinations = levelOk;
			uint32_t destTownId;
			int32_t destDist = -1;
			// Player-proximity travel-destination weighting (2026-06-15): for hibernated bots,
			// weight towns by anchor proximity to their POI footprint. Awake / no-anchor → uniform.
			const bool proxTravel = livenessCfg_.proxEnabled && bot.hibernated && !currentAnchorPts_.empty();
			if (proxTravel) {
				std::vector<int32_t> w(destinations.size());
				std::vector<int32_t> dist(destinations.size());
				std::vector<uint32_t> cam(destinations.size(), 0);   // #303
				for (size_t i = 0; i < destinations.size(); ++i) {
					dist[i] = minChebToTown(destinations[i], bot.guid, &cam[i]);
					w[i] = livenessCfg_.proxBaselineWeight + proximityBonus(dist[i]);
				}
				const size_t pick = weightedPick(w);
				destTownId = destinations[pick];
				destDist = dist[pick];
				if (destTownId != bot.townId) {
					proxCamCharge(cam[pick], bot.guid, destDist, livenessCfg_.proxMidTiles);
				}
			} else {
				// Re-pick excluding the bot's own town rather than treating a same-town draw as a
				// failed activity: "travel" that lands where you already are is a wasted draw, not
				// an unavailable activity. Only genuinely having nowhere to go is a failure.
				std::vector<uint32_t> away;
				away.reserve(destinations.size());
				for (uint32_t d : destinations) { if (d != bot.townId) away.push_back(d); }
				destTownId = away.empty()
					? bot.townId
					: away[uniform_random(0, static_cast<int32_t>(away.size()) - 1)];
			}
			if (destTownId != bot.townId) {
				s_rerollTravel++; recordActOutcome(ActOutcome::Travel);
				if (proxTravel) recordProxSelection(destDist, "travel", bot.guid, fmt::format("town {}", destTownId));
				auto nameIt = travelTownNames_.find(destTownId);
				std::string destName = (nameIt != travelTownNames_.end()) ? nameIt->second
					: fmt::format("town {}", destTownId);
				startTravel(bot, destTownId);
				castLog(bot, fmt::format("REROLL: Traveling to {} (roll={}, range={}-{})",
					destName, roll, cumulative - wTravel + 1, cumulative));
				return;
			} else {
				s_rerollTravelSame++;
			}
		}
		// Nowhere to travel from this town -- fallback dwell, fresh roll next time.
		s_rerollTravelFail++; recordActOutcome(ActOutcome::TravelFail);
		rerollFallbackDwell(bot, "travel_none");
		return;
	}

	// Rounding guard. Integer percentages can leave `roll` one past the last cumulative bound
	// when a table has been normalised. Never fall out of this function silently: that would
	// leave the bot with no activity AND no dwell, frozen until the cooldown expires.
	s_rerollRoundingTail++; recordActOutcome(ActOutcome::RoundingTail);
	rerollFallbackDwell(bot, "rounding_tail");
}

// ============================================================================
// PZ-blocked roaming (Feature 2)
// ============================================================================
// While a bot is genuinely pz-locked (real 60s server lock after a PvP hit) it cannot enter the
// depot/temple/boat protection zones, so the normal depot-anchored "mill around" behavior is
// unreachable. This keeps it moving in non-PZ space (turn-in-place / short walks to a nearby
// non-PZ tile) until the lock clears. Returns true if it consumed the tick (caller skips the rest
// of doIdle/doDwelling so we don't fight the walk).
bool BotEngine::handlePzRoam(BotState& bot) {
	if (!g_configManager().getBoolean(BOT_PZROAM_ENABLE)) return false;
	auto player = bot.getPlayer();
	if (!player || !player->isPzLocked()) return false;

	// Don't interfere with an active errand/walk/floor-change — but DO own the tick while
	// pz-locked so depot-locker / activity-reroll idle logic doesn't try to route into a PZ.
	if (bot.hasWalkTarget || bot.followingCityRoute || bot.fcState != FloorChangeState::NONE) return false;
	if (!player->listWalkDir.empty()) return true; // let the current mill-around walk finish

	int64_t now = OTSYS_TIME();
	auto& next = s_pzRoamNextTime[bot.guid];
	if (next == 0 || now < next) {
		if (next == 0) {
			next = now + uniform_random(g_configManager().getNumber(BOT_PZROAM_INTERVAL_MIN_SEC),
									   g_configManager().getNumber(BOT_PZROAM_INTERVAL_MAX_SEC)) * 1000LL;
		}
		return true; // waiting between actions — hold the tick
	}
	next = now + uniform_random(g_configManager().getNumber(BOT_PZROAM_INTERVAL_MIN_SEC),
							   g_configManager().getNumber(BOT_PZROAM_INTERVAL_MAX_SEC)) * 1000LL;

	int32_t stayPct = static_cast<int32_t>(g_configManager().getNumber(BOT_PZROAM_STAY_PCT));
	if (uniform_random(1, 100) <= stayPct) {
		static const Direction kDirs[4] = { DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST };
		if (!botMoveIdleFacing(bot, player)) // #198: face a player nearby, else a random way
			botTurn(player, kDirs[uniform_random(0, 3)]);
		castLog(bot, "PZROAM: staying (turn in place)");
	} else {
		Position dest = findRandomTileNear(bot.currentPos, 4, /*pzFilter=*/0); // non-PZ only
		if (dest.x > 0 && dest.z == bot.currentPos.z && !(dest == bot.currentPos)) {
			goToWithDoors(bot, dest, 0);
			castLog(bot, fmt::format("PZROAM: roaming to non-PZ ({},{},{})", dest.x, dest.y, dest.z));
		} else {
			castLog(bot, "PZROAM: no non-PZ tile nearby, staying");
		}
	}
	return true;
}


// ============================================================================
// Spectator cache (Gesior b_possible_targets pattern, 2026-05-27)
// ============================================================================
// At 30 active bots × 5Hz × multiple scans/tick, redundant Spectators::find calls
// at the same bot position dominate the per-bot CPU profile. Gesior's analogous
// pattern: each bot caches its 8x6 single-floor scan result for 3 ticks (600ms),
// matching the cadence of updatePossibleTargets in his think.lua.
//
// We mirror this: cache is refreshed at most every SPECTATOR_CACHE_TTL_MS,
// storing only Creature IDs (no shared_ptr → no lifetime extension). Call sites
// resolve via g_game().getCreatureByID and recheck isRemoved/health.
//
// Cache is intentionally NOT invalidated on bot movement — a 600ms TTL allows
// the bot to move 1-2 tiles between refreshes, which is acceptable for target
// SELECTION (the candidate set is mostly stable). AOE damage evaluation paths
// must NOT use this cache: monsters may have moved within the window and the
// damage calculation needs exact positions at cast time.

void BotEngine::refreshSpectatorCacheIfStale(BotState& bot) {
	int64_t now = OTSYS_TIME();
	if (now < bot.cachedSpectatorsExpiry) { botCacheHit(BotCacheId::Spectators); return; }
	const uint64_t specStartUs = botMonoUs(); // Phase 5 instrumentation

	bot.cachedPlayerIds.clear();
	bot.cachedMonsterIds.clear();

	// Single scan at the largest range used by selection sites (MONSTER_SCAN_RADIUS).
	// Sites needing tighter ranges re-check distance against bot.currentPos at use.
	auto specs = Spectators().find<Creature>(bot.currentPos, false,
		MONSTER_SCAN_RADIUS_X, MONSTER_SCAN_RADIUS_X,
		MONSTER_SCAN_RADIUS_Y, MONSTER_SCAN_RADIUS_Y);
	for (const auto& c : specs) {
		if (!c || c->isRemoved() || c->getHealth() <= 0) continue;
		if (c->getPlayer()) {
			bot.cachedPlayerIds.push_back(c->getID());
		} else if (c->getMonster()) {
			bot.cachedMonsterIds.push_back(c->getID());
		}
	}
	bot.cachedSpectatorsExpiry = now + SPECTATOR_CACHE_TTL_MS;
	const uint64_t specUs = botMonoUs() - specStartUs;
	botCacheMiss(BotCacheId::Spectators, specUs);
	botCostCredit(BCB_SPECT, specUs); // #395: the measurement above, no extra clock read
}

// ============================================================================
// Main tick
// ============================================================================

void BotEngine::tick() {
	// JITTER DIAGNOSTIC (the jitter root-cause analysis §3.3):
	// threshold-gated tick body + gap timing. Zero overhead at steady state.
	static int64_t s_lastTickEnd = 0;
	// PERF_INVESTIGATION_2026-05-24 Phase A: rolling EWMA of tickBody for load-aware
	// virtual-sim budget. Single-pole filter α=0.3 over ~10 ticks. tickBody only
	// (not tickGap) because tickGap is contaminated by OS preemption unrelated to
	// our work. Initialized to 0 on .so load → first ticks get full catch-up budget,
	// which is intended (re-load should run all deferred work promptly).
	static double s_loadEwmaMs = 0.0;
	// JITTER FIX 2026-06-10: real clock — with the cached OTSYS_TIME, body/vt/fne
	// always read 0 and the EWMA never moved (Phase-A budget tiers were inert).
	int64_t jitter_tickStart = botMonoMs();
	int64_t jitter_tickGap = (s_lastTickEnd > 0) ? (jitter_tickStart - s_lastTickEnd) : 0;
	// PERF HARNESS: thread CPU at tick entry. Paired with the wall clock at tick exit this is
	// what separates "computing" from "blocked" from "preempted" -- see BotPerfStats.
	const uint64_t perf_cpuStartUs = botThreadCpuUs();
	// Tier 3-5 deadline reference. Everything the bot loop does is deferrable; tiers 1-2 are not.
	s_tickBodyStartMs = jitter_tickStart;
	// Per-phase wall durations for this tick, filled by the BotPhaseTimer scopes below. Kept so
	// the worst-tick register can name the phase that dominated a spike.
	int64_t perf_phaseUs[static_cast<size_t>(BotTickPhase::COUNT)] = {};

	// BOT_LIVENESS_PACK perf hotfix: refresh liveness config cache once per tick
	// (no-op if last refresh was <5s ago). All hot-path config reads in this
	// engine (getPOIWeight, tickLivenessBehaviors, botStartAutoWalk, crowd cap)
	// now consult livenessCfg_ instead of g_configManager().getNumber(BOT_*) on
	// every read. Saves ~22% CPU at 500 bots — the dispatcher was caught in
	// ConfigManager::getInstance under saturation (gdb stack trace).
	{
		BotPhaseTimer _pt(botPerf_.phase[0], perf_phaseUs[0]);
		refreshLivenessCfgIfStale(5000);
	}
	// Party-follow teleport de-collision set is per-tick — reset at tick top so the
	// in-tick reservations made by chooseSafePartyFollowPos never carry across ticks.
	s_partyFollowReservedThisTick.clear();
	// BOT_PARTY_LEAK_FIX: reconciliation sweep (self-throttled to PARTY_LEAK_SWEEP_MS).
	{
		BotPhaseTimer _pt(botPerf_.phase[1], perf_phaseUs[1]);
		sweepStaleCanaryParties();
	}
	tickResidents(OTSYS_TIME()); // Free without residents
	// #78 bot guilds: poll the async reconcile, then set a few Players per tick (no-op when off/done).
	tickGuilds(OTSYS_TIME());
	// #81 player guilds opting in: invite poll/decide/write + guild-channel lines (free while the switch is off).
	tickGuildPlayers(OTSYS_TIME());
	flushBotPvpHits(OTSYS_TIME());
	// #452: real members of player guilds that have bots, hit by a player (self-throttled 500 ms; free
	// without bots in player guilds or with the assist switch off).
	scanPlayerGuildAssist(OTSYS_TIME());
	// #80 guild assist: paced ally wakes, call ends, spaced logouts (self-throttled; free with no call).
	if (!assistCalls_.empty() || !assistAllies_.empty() || OTSYS_TIME() >= assistNextSummaryMs_) {
		tickGuildAssist(OTSYS_TIME());
	}
	s_laneReservedThisTick.clear(); // Phase 7: per-tick lane-tile claims
	s_partyFormationClaims.clear(); // P8 inc2: per-tick formation-slot claims
	tickTradeSweep(OTSYS_TIME()); // #69: stale trade sessions + credit/rate map caps (self-throttled 1 s)
	tickLfg(OTSYS_TIME());        // #451: queued World Chat LFG recruit PMs (free when none are queued)
	// #261: `wakeproximity off` is a lease; one compare per tick while on.
	if (!s_wakeProximityOn) [[unlikely]] {
		tickWakeProxExpiry(OTSYS_TIME());
	}
	if (s_keepAwakeUntilMs != 0) [[unlikely]] {
		tickKeepAwake(OTSYS_TIME()); // #109 scale test
	}

	// BOT_PARTY_TRAIL_FOLLOW: sample wanted leaders' footsteps at the full engine cadence
	// (200ms, independent of each leader's own isTickDue phase — sampling inside processBot
	// would drop to 400ms and miss steps) + the unconditional 60s [PTRAIL] summary. Free at
	// steady state: empty-map check inside the recorder, 60s clock inside the emitter.
	{
		const int64_t trailNowMs = OTSYS_TIME();
		{
			BotPhaseTimer _pt(botPerf_.phase[2], perf_phaseUs[2]);
			recordLeaderTrails(trailNowMs);
			emitPtrailSummaryIfDue(trailNowMs);
			emitRecoveryStatsIfDue(trailNowMs); // #98 [RESUP_STALL] + #100 [OSC] 60 s counters
		}
		{
			constexpr auto TEAM_LOOT = static_cast<size_t>(BotTickPhase::TeamLoot);
			BotPhaseTimer _pt(botPerf_.phase[TEAM_LOOT], perf_phaseUs[TEAM_LOOT]);
			tickTeamLoot(trailNowMs);
		}

		// BOT_PARTY_INVITE_RENDEZVOUS. Both are free at steady state: the invite poll returns on
		// an O(1) presence gate plus its own cadence check, and the assembly supervisor returns
		// on an empty-map check (no records exist unless a party is mid-assembly). Deliberately
		// driven here at tick top rather than from doParty/doPartyHunt — during assembly no
		// member is in PARTY state yet, so a per-bot dispatch would never run.
		{
			BotPhaseTimer _pt(botPerf_.phase[3], perf_phaseUs[3]);
			tickPartyInvites(trailNowMs);
		}
		{
			BotPhaseTimer _pt(botPerf_.phase[4], perf_phaseUs[4]);
			tickPartyAssembly(trailNowMs);
		}

		// BOT_AMBIENT_ROAM supervisor. Driven here rather than per-bot for the same reason the
		// assembly supervisor is: injection has to pick a bot that is currently HIBERNATED, and
		// hibernated bots are never dispatched. Session VALIDATION deliberately runs even with no
		// anchors and even when the feature is switched off — that is exactly when "the player is
		// gone" has to be noticed and the held bots let go.
		{
			BotPhaseTimer _pt(botPerf_.phase[5], perf_phaseUs[5]);
			tickAmbientRoam(trailNowMs);
			tickPlaceGuard(trailNowMs); // #32 placement guards: indexes, Dawnport sweep, 5-min summary
		}
	}

	// BOT_CHAT_LIVENESS_V2 Phase F: fire due keyword/PM replies. Empty-vector
	// check inside makes this free at steady state.
	{
		BotPhaseTimer _pt(botPerf_.phase[6], perf_phaseUs[6]);
		processPendingReplies(OTSYS_TIME());
		processCorpusReplies(OTSYS_TIME()); // #416 corpus bursts / conversations + 10-min report
	}

	{
		BotPhaseTimer _pt(botPerf_.phase[7], perf_phaseUs[7]);
		doPopulationManagement();
		// Debug isolation (#124): backstop for any path that brings a non-pinned bot back
		// without passing the activate/wake gates. Expected to find nothing after the
		// `debugisolate on` sweep; every hit is logged as [DEBUG_ISOLATE] despawned.
		if (debugIsolate_) {
			const int64_t nowMs = OTSYS_TIME();
			if (nowMs >= debugIsolateNextSweepMs_) {
				debugIsolateNextSweepMs_ = nowMs + 1000;
				debugIsolateSweep("tick sweep");
			}
		}
	}

	// PERF_INVESTIGATION_2026-05-24 Phase B (2026-06-01): keep the density-cap anchor
	// cluster cache warm and emit the periodic [DENSITY] summary at 60s cadence even
	// when no wakes happen. Cheap (≤1µs) at steady state when cache is fresh.
	{
		BotPhaseTimer _pt(botPerf_.phase[8], perf_phaseUs[8]);
		refreshAnchorsIfStale(100);
	}

	// PERF_INVESTIGATION_2026-05-24 Phase A: load-aware virtual-sim budget. Called
	// every tick with a wall-clock budget derived from s_loadEwmaMs. Replaces the
	// prior 5s gate + 4-bucket round-robin model — virtualTick now self-throttles
	// via its budget and defers on demand when the dispatcher is under pressure.
	// Budget tiers chosen so steady-state load (< 30ms tickBody) gets generous catch-up
	// (3ms = ~120 bots/tick), moderate load (30-60ms) gets gentle progress (1ms),
	// and high load (≥ 60ms) defers entirely. See progress log entry 2026-05-31 in
	// the perf investigation notes.
	int64_t jitter_virtualTickMs = 0;
	{
		constexpr int64_t VT_THRESH_GENTLE_MS = 30;
		constexpr int64_t VT_THRESH_SKIP_MS = 60;
		constexpr int64_t VT_BUDGET_LOW_MS = 3;
		constexpr int64_t VT_BUDGET_GENTLE_MS = 1;

		int64_t budget_ms;
		if (s_loadEwmaMs < static_cast<double>(VT_THRESH_GENTLE_MS)) {
			budget_ms = VT_BUDGET_LOW_MS;
		} else if (s_loadEwmaMs < static_cast<double>(VT_THRESH_SKIP_MS)) {
			budget_ms = VT_BUDGET_GENTLE_MS;
		} else {
			budget_ms = 0;
			static int64_t s_lastVtDeferWarn = 0;
			int64_t now_ms = OTSYS_TIME();
			if (now_ms - s_lastVtDeferWarn > 60000) {
				s_lastVtDeferWarn = now_ms;
				botlog::debug("[VT_DEFER] loadEwma={:.1f}ms (>={}ms threshold) — virtual sim skipped this tick",
					s_loadEwmaMs, VT_THRESH_SKIP_MS);
			}
		}

		if (budget_ms > 0) {
			int64_t vt_start = botMonoMs();
			virtualTick(budget_ms);
			jitter_virtualTickMs = botMonoMs() - vt_start;
		}
	}

	// Liveness diagnostics (2026-06-09): [PROXIMITY] log every 60s.
	// Surfaces per-anchor bot ring inventory + wake outcomes so we can tell whether
	// "few awake bots near depot" is caused by no-bots-virtually-there, density cap
	// gating, or silent wake failures. Sent to system log + all admins (GMs/GODs)
	// via in-game server log channel. Counters reset after emission.
	// #284: hibernated positions to the DB (async, once a period).
	tickPositionFlush();
	// #275: [INVIEW] 60s line (in-view materialisations / vanishes, holds, walk-ins).
	inViewRollAndLog(OTSYS_TIME());
	// Seasonal events: world-state refresh (3 s) + the [EVENT] 60s summary.
	eventTick(OTSYS_TIME());
	// Boss raids: the daily call, the wakes at the entrances, the director (every 250 ms while one runs).
	raidTick(OTSYS_TIME());
	// #67: Mini World Change portal hunts (Nightmare Isles): portal scan + the [MWC_HUNT] 60s line.
	seasonHuntTick(OTSYS_TIME());
	static int64_t s_lastProximityLog = 0;
	if (OTSYS_TIME() - s_lastProximityLog > 60000) {
		s_lastProximityLog = OTSYS_TIME();
		std::string report = buildProximityReport();
		botlog::debug("{}", report);
		// In-game chat broadcast intentionally disabled: was spamming the admin
		// console every 60s. Pull on demand via "/cavebot population" (merged
		// surface — also prints this proximity report). Journal log above retained.
		wakeTried60s_ = 0;
		wakeGated60s_ = 0;
		wakeGranted60s_ = 0;
		wakeDeferred60s_ = 0;
		// #255: test-scope wake switch. Silent while on (the default) -- nothing is suppressed then.
		if (!s_wakeProximityOn) {
			botlog::debug("{}", wakeProxReport(s_wakeProx60s, "60s"));
		}
		if (!s_wakeProxSettle.empty() || s_wakeProxSettleHeld60s > 0) {
			botlog::debug("[WAKEPROX] settle 60s: held {} in-view wake offer(s) from {} bot(s); {} bot(s) still settling, "
				"window ends in {}s", s_wakeProxSettleHeld60s, s_wakeProxSettleHeldBots.size(), s_wakeProxSettle.size(),
				std::max<int64_t>(0, (s_wakeProxSettleUntilMs - OTSYS_TIME()) / 1000));
			s_wakeProxSettleHeld60s = 0;
			s_wakeProxSettleHeldBots.clear();
		}
		wakeProxRollWindow();
		// #119 (review): the live cost of goTo's direct-first attempt. missPerAwakeBot is the
		// figure that matters: the per-bot limiter caps it at 20/min; healthy is far below.
		{
			uint32_t awakeBots = 0;
			for (const auto& b : bots_) {
				if (b.active && !b.hibernated) awakeBots++;
			}
			botlog::debug("{}", botMove60sSummary());
			botlog::debug("[DIRECT_FIRST] 60s hit={} miss={} suppressed={} awake={} missPerAwakeBot={:.1f}",
				s_directFirstHit60s, s_directFirstMiss60s, s_directFirstSuppressed60s, awakeBots,
				awakeBots ? static_cast<double>(s_directFirstMiss60s) / awakeBots : 0.0);
			s_directFirstHit60s = 0;
			s_directFirstMiss60s = 0;
			s_directFirstSuppressed60s = 0;
			// #228: authored-route waypoints the walker could not reach. backoff >> fails is the fix
			// working (a failing waypoint no longer searches every tick); chains > 0 is the regression.
			// #248: oracle = searches the component verdict replaced; auditFalse must stay 0; searchMsMax is
			// the slowest failed attempt (acceptance < 2 ms for the woken-quest-bot case).
			botlog::debug("[WP_NAVFAIL] 60s fails={} backoff={} resume={} walk={} none={} skips={} chains={} awake={} "
				"oracle={} oracleRun={} oracleRunWps={} oracleMsMax={:.2f} held={} audit={} auditFalse={} searchMsMax={:.2f} searchMsAvg={:.2f} "
				"recoverSkipped={} seqKept={}",
				s_wpNav60sFails, s_wpNav60sBackoff, s_wpNav60sResume, s_wpNav60sWalk, s_wpNav60sNone,
				s_wpNav60sSkips, s_wpNav60sChains, awakeBots, s_wpNav60sOracle, s_wpNav60sOracleRun, s_wpNav60sOracleRunWps,
				s_wpNav60sOracleUsMax / 1000.0, s_wpNav60sOracleHeld,
				s_wpNav60sOracleAudit, s_wpNav60sOracleFalse, s_wpNav60sSearchUsMax / 1000.0,
				s_wpNav60sFails ? s_wpNav60sSearchUs / 1000.0 / s_wpNav60sFails : 0.0,
				s_wpNav60sSkippedWps, s_wpNav60sSeqKept);
			s_wpNav60sFails = s_wpNav60sBackoff = s_wpNav60sResume = s_wpNav60sWalk = 0;
			s_wpNav60sSkippedWps = s_wpNav60sSeqKept = 0;
			// #423: Player saves at hibernate (async, save queue) / deactivate (sync). Cost check: deactMsMax
			// (dispatcher time, one save) and DISP_SLOW near a deactivate; hib is queued work, not dispatcher.
			// #434: seededOnly = saves skipped because only seeded items changed (subset of the *Clean counts).
			botlog::debug("[BOT_SAVE] 60s hib={} hibClean={} deact={} deactClean={} deactMsMax={:.1f} rebase={} seededOnly={}",
				s_botSave60sHib, s_botSave60sHibClean, s_botSave60sDeact, s_botSave60sDeactClean,
				s_botSave60sDeactUsMax / 1000.0, s_botSave60sRebase, s_botSave60sSeededOnly);
			s_botSave60sHib = s_botSave60sHibClean = s_botSave60sDeact = s_botSave60sDeactClean = s_botSave60sRebase = 0;
			s_botSave60sSeededOnly = 0;
			s_botSave60sDeactUsMax = 0;
			s_wpNav60sNone = s_wpNav60sSkips = s_wpNav60sChains = 0;
			s_wpNav60sOracle = s_wpNav60sOracleHeld = s_wpNav60sOracleAudit = s_wpNav60sOracleFalse = 0;
			s_wpNav60sSearchUsMax = s_wpNav60sSearchUs = s_wpNav60sOracleUsMax = 0;
			s_wpNav60sOracleRun = s_wpNav60sOracleRunWps = 0;
			// #238: off-floor waypoints. Healthy: resume + hopOk carry them, skips stay a small
			// residue (noplan cases); skips >> resume + hop is the regression.
			// #299: budget = hops past the old flat cap of 4; budgetOut should stay ~0; fcWalkTo = walk-on FC
			// waypoints walked to, not onto.
			botlog::debug("[WP_OFFFLOOR] 60s resume={} hop={} hopOk={} hopFail={} noplan={} wait={} skips={} skipRun={} skipRunWps={} awake={} "
				"budget={} budgetOut={} fcWalkTo={} rearm={} refused={} aborts={} slowPlans={} stalled={}",
				s_wpOff60sResume, s_wpOff60sHop, s_wpOff60sHopOk, s_wpOff60sHopFail, s_wpOff60sNoPlan,
				s_wpOff60sWait, s_wpOff60sSkips, s_wpOff60sSkipRun, s_wpOff60sSkipRunWps, awakeBots,
				s_wpOff60sBudget, s_wpOff60sBudgetOut, s_wpOff60sFcWalkTo, s_wpOff60sHopRearm, s_wpOff60sHopRefused,
				s_wpOff60sAborts, s_wpOff60sSlowPlans, s_wpOff60sStalled);
			s_wpOff60sAborts = s_wpOff60sSlowPlans = s_wpOff60sStalled = 0;
			s_wpOff60sResume = s_wpOff60sHop = s_wpOff60sHopOk = s_wpOff60sHopFail = 0;
			s_wpOff60sNoPlan = s_wpOff60sWait = s_wpOff60sSkips = s_wpOff60sSkipRun = s_wpOff60sSkipRunWps = 0;
			s_wpOff60sBudget = s_wpOff60sBudgetOut = s_wpOff60sFcWalkTo = s_wpOff60sHopRearm = s_wpOff60sHopRefused = 0;
			// #246: planner-leg chunks aimed along the walk-step field, and the stuck clock's walking
			// re-arms. steer = chunks the field aimed >3 tiles off the straight line (where it mattered);
			// timeouts should stay near 0 (a ZLEG skipped on the clock is a `pathout stuck`).
			botlog::debug("[WP_FIELD] 60s chunks={} steer={} miss={} rearm={} timeouts={} awake={}",
				s_wpField60sChunks, s_wpField60sSteer, s_wpField60sMiss, s_wpField60sRearm, s_wpField60sTimeouts, awakeBots);
			s_wpField60sChunks = s_wpField60sSteer = s_wpField60sMiss = s_wpField60sRearm = s_wpField60sTimeouts = 0;
			wpRankRollupTick(); // #6: [WP_RANK], self-gated to every 30 min
			efficiencyJournal(); // [EFFICIENCY], self-gated to every 10 min
		}
		partyExitSummaryTick(); // #263/#264: self-gated to every 5 min
		townPickSummaryTick(); // #389: [TOWN_PICK] 5m, self-gated
		// #253/#270: bots whose town is not the town they stand in (findNearestTown, the engine's own
		// reading; the Adventurer's Stone island reads as no town and is skipped). Awake bots resync on
		// every step, so the signal is the hibernated column. Hunting bots keep their script's town by
		// design and are counted apart; idle+dwell+travel (minus `transit`, a landed journey still
		// walking in from a dock that stands in another town's area: before #282 Feyrist's was in Thais)
		// is the number that should be ~0. `rosh` (#291) is the Roshamuul share of that number.
		{
			uint32_t checked = 0, mmAwake = 0, mmHib = 0, mmIdle = 0, mmTravel = 0, mmTransit = 0, mmHunt = 0, mmOther = 0;
			uint32_t mmRosh = 0; // #291: counted (idle/travel/other) mismatches with Roshamuul at either end
			std::string examples;
			int nEx = 0;
			for (const auto& b : bots_) {
				if (!b.active || b.resident || b.currentPos.x == 0) continue;
				const uint32_t nearTown = findNearestTown(b.currentPos);
				if (nearTown == 0) continue;
				checked++;
				if (nearTown == b.townId) continue;
				(b.hibernated ? mmHib : mmAwake)++;
				bool counted = true;
				switch (b.state) {
					case BotAIState::IDLE:
					case BotAIState::DWELLING: mmIdle++; break;
					case BotAIState::TRAVELING:
						if (b.travelPhase == "walk_from_boat" || b.travelPhase == "teleported" || b.travelPhase == "arrived"
							|| b.travelPhase == "cross_shrine") { // #282: mid-crossing, at the hub between towns
							mmTransit++;
							counted = false;
						} else {
							mmTravel++;
						}
						break;
					case BotAIState::HUNTING: mmHunt++; counted = false; break;
					default: mmOther++; break;
				}
				if (counted && (b.townId == ROSHAMUUL_TOWN_ID || nearTown == ROSHAMUUL_TOWN_ID)) {
					mmRosh++;
				}
				if (counted && nEx < 3) {
					examples += fmt::format(" {}:{}->{}@({},{},{}){}{}", b.name, b.townId, nearTown, b.currentPos.x,
						b.currentPos.y, b.currentPos.z, botStateName(b.state), b.hibernated ? "/hib" : "");
					nEx++;
				}
			}
			botlog::debug("[TOWN_POS] 60s checked={} mismatch={} awake={} hib={} idle={} travel={} transit={} hunt={} other={} rosh={}{}{}",
				checked, mmAwake + mmHib, mmAwake, mmHib, mmIdle, mmTravel, mmTransit, mmHunt, mmOther, mmRosh,
				examples.empty() ? "" : " ex:", examples);
		}
		// #130 (review): goToWide's live cost. Always logged (zeros included), so its absence means
		// an old build, not "no searches". Healthy: maxPerTick <= 2 (the cap), msMax well under 50.
		{
			uint32_t p50Us = 0;
			if (!s_wide60sUs.empty()) {
				auto mid = s_wide60sUs.begin() + static_cast<std::ptrdiff_t>(s_wide60sUs.size() / 2);
				std::nth_element(s_wide60sUs.begin(), mid, s_wide60sUs.end());
				p50Us = *mid;
			}
			botlog::debug("[WIDE] 60s runs={} ok={} fcLeg={} msP50={:.2f} msMax={:.2f} maxPerTick={} deferred={} cooldownSkips={}",
				s_wide60sRuns, s_wide60sOk, s_wide60sFcLeg, p50Us / 1000.0, s_wide60sUsMax / 1000.0,
				s_wide60sMaxPerTick, s_wide60sDeferred, s_wide60sCooldownSkips);
			// #166: bot-to-bot blocking, always on (rare by construction: only a FAILED nav probes).
			if (s_block60sProbes > 0 || s_block60sEvents > 0 || s_yield60sAsked > 0) {
				botlog::debug("[BOT_BLOCKED] 60s probes={} botBlocked={} bots={} walled={} giveups={} "
					"yieldAsked={} yieldMoved={} yieldNoTile={} waits={} party={} partyFixed={}{}",
					s_block60sProbes, s_block60sEvents, s_block60sBots.size(), s_block60sWalled, s_block60sGiveups,
					s_yield60sAsked, s_yield60sMoved, s_yield60sNoTile, s_yield60sWaits, s_yield60sParty, s_yield60sPartyFixed,
					s_botYieldParty ? "" : " partyYield=off");
			}
			// Steps a bot took onto a tile holding a creature it may pass (by the server's rule), and the waits at
			// blocked spots. Always logged (zeros included): its absence means an old build.
			{
				std::string by;
				for (const auto& [k, v] : s_wt60sBy) {
					by += fmt::format(" {}={}", k, v);
				}
				botlog::debug("{}", houseExitSummary60s()); // always logged (zeros included)
				botlog::debug("{}", sharedDepotTiles60s());
				botlog::debug("[WALKTHROUGH] 60s steps={} bots={} probeSkips={} total={} expertPvp={}{}", s_wt60sSteps, s_wt60sBots.size(),
					s_wt60sProbeSkips, s_wtTotalSteps, botcompat::expertPvpOn() ? 1 : 0, by);
				botlog::debug("[CROWD] 60s waits={} clear={} timeout={} yield={} repick={} giveupUnreachable={} giveupBlocked={} waitMsAvg={} waitMsMax={} "
					"rollHit={} rollMiss={} pushes={} pushOk={} pushFail={} pushNoTile={} pushCapped={} pushCool={} pushNotPushable={} pushReal={} "
					"| total waits={} clear={} timeout={} repick={} giveupUnreachable={} giveupBlocked={} rollHit={} rollMiss={} pushes={} pushOk={} "
					"pushFail={} pushReal={} pushChancePct={} | npc={} npcNotPushable={} npcTalking={} npcPushes={} npcPushOk={} npcTotal={} "
					"npcPushesTotal={} npcPushOkTotal={} pushNpcs={}",
					s_crowd60sWaits, s_crowd60sClear, s_crowd60sTimeout, s_crowd60sYield, s_crowd60sRepick, s_crowd60sGiveUnreach, s_crowd60sGiveBlocked,
					(s_crowd60sClear + s_crowd60sTimeout) ? s_crowd60sWaitMsSum / (s_crowd60sClear + s_crowd60sTimeout) : 0, s_crowd60sWaitMsMax,
					s_crowd60sRollHit, s_crowd60sRollMiss, s_crowd60sPush, s_crowd60sPushOk, s_crowd60sPushFail, s_crowd60sPushNoTile, s_crowd60sPushCap,
					s_crowd60sPushCool, s_crowd60sPushNotPushable, s_crowd60sPushReal,
					s_crowdTotWaits, s_crowdTotClear, s_crowdTotTimeout, s_crowdTotRepick, s_crowdTotGiveUnreach, s_crowdTotGiveBlocked,
					s_crowdTotRollHit, s_crowdTotRollMiss, s_crowdTotPush, s_crowdTotPushOk, s_crowdTotPushFail, s_crowdTotPushReal,
					g_configManager().getNumber(BOT_CROWD_PUSH_CHANCE_PCT), s_crowd60sNpc, s_crowd60sNpcNotPushable, s_crowd60sNpcTalk,
					s_crowd60sNpcPush, s_crowd60sNpcPushOk, s_crowdTotNpc, s_crowdTotNpcPush, s_crowdTotNpcPushOk,
					g_configManager().getBoolean(BOT_CROWD_PUSH_NPCS) ? 1 : 0);
				s_crowd60sNpc = s_crowd60sNpcNotPushable = s_crowd60sNpcTalk = s_crowd60sNpcPush = s_crowd60sNpcPushOk = 0;
				s_crowd60sRollHit = s_crowd60sRollMiss = s_crowd60sPush = s_crowd60sPushOk = s_crowd60sPushFail = s_crowd60sPushNoTile = 0;
				s_crowd60sPushCap = s_crowd60sPushCool = s_crowd60sPushNotPushable = s_crowd60sPushReal = 0;
				s_wt60sSteps = s_wt60sProbeSkips = s_wt60sLogs = 0;
				s_wt60sBots.clear();
				s_wt60sBy.clear();
				s_crowd60sWaits = s_crowd60sClear = s_crowd60sTimeout = s_crowd60sRepick = s_crowd60sGiveUnreach = s_crowd60sGiveBlocked = 0;
				s_crowd60sWaitMsMax = s_crowd60sYield = 0;
				s_crowd60sWaitMsSum = 0;
			}
			// #352: combat movement. Acceptance: farHold=0 always (bot_engine_impl.hpp has the fields).
			// #420: hazard = keep-distance moves refused for a step-in MoveEvent cell.
			if (s_chase60sTicks > 0 || s_chase60sTrims > 0 || s_chase60sHazard > 0) {
				botlog::debug("[CHASE] 60s ticks={} trims={} oldEnd={} oldHold={} farHold={} noPath={} ekYields={} hazard={}",
					s_chase60sTicks, s_chase60sTrims, s_chase60sOldEnd, s_chase60sOldHold, s_chase60sFarHold,
					s_chase60sNoPath, s_chase60sYield, s_chase60sHazard);
			}
			s_chase60sTicks = s_chase60sTrims = s_chase60sOldEnd = s_chase60sOldHold = s_chase60sFarHold = 0;
			s_chase60sNoPath = s_chase60sYield = s_chase60sHazard = 0;
			// Totals of the arm in use since the engine start (/cavebot runaway status has both).
			if (runawayStats().fightMs > 0) botlog::debug("[RUNAWAY] 60s {}", runawayReport(s_runawayEnabled));
			logTeamLoot();
			// #267: found paths round a bot. taken30 is the acceptance signal (~0 with the hold on).
			if (s_detour60sChecks > 0) {
				botlog::debug("[BOT_DETOUR] 60s checks={} probes={} botDetours={} held={} mutual={} taken={} taken30={} maxExtra={} hold={}",
					s_detour60sChecks, s_detour60sProbes, s_detour60sBot, s_detour60sHeld, s_detour60sMutual, s_detour60sTaken,
					s_detour60sTaken30, s_detour60sMaxExtra, s_botDetourHold ? "on" : "off");
			}
			s_detour60sChecks = s_detour60sProbes = s_detour60sBot = s_detour60sHeld = s_detour60sMutual = 0;
			s_detour60sTaken = s_detour60sTaken30 = s_detour60sMaxExtra = 0;
			s_block60sProbes = s_block60sEvents = s_block60sWalled = s_block60sGiveups = 0;
			s_yield60sAsked = s_yield60sMoved = s_yield60sNoTile = s_yield60sWaits = 0;
			s_yield60sParty = s_yield60sPartyFixed = 0;
			s_block60sBots.clear();
			s_wide60sRuns = 0;
			s_wide60sOk = 0;
			s_wide60sFcLeg = 0;
			s_wide60sDeferred = 0;
			s_wide60sCooldownSkips = 0;
			s_wide60sMaxPerTick = 0;
			s_wide60sUsMax = 0;
			s_wide60sUs.clear();
		}
		// #135: the z-planner's cost split. Always logged (zeros included). searchMs = total - flood:
		// the graph search's own fan-out versus the leg pricer's reachability floods. Healthy: no
		// abort, p99 well under Z_PLAN_SEARCH_BUDGET_MS (15 ms), armed=0.
		{
			uint32_t p50Us = 0, p99Us = 0;
			if (!s_zStat60sUs.empty()) {
				std::sort(s_zStat60sUs.begin(), s_zStat60sUs.end());
				p50Us = s_zStat60sUs[s_zStat60sUs.size() / 2];
				p99Us = s_zStat60sUs[std::min(s_zStat60sUs.size() - 1, s_zStat60sUs.size() * 99 / 100)];
			}
			const uint32_t runs = s_zStat60sRuns;
			botlog::debug("[ZPLAN_STAT] 60s runs={} ok={} fail={} abort={} armed={} shortcut={} msP50={:.2f} msP99={:.2f} "
				"msMax={:.2f} floodShare={}% floods={} settlesAvg={:.0f} legsAvg={:.0f} adhocAvg={:.1f} reachEvict={} oracle={} "
				"stallMem={} stallOk={}",
				runs, s_zStat60sOk, s_zStat60sFail, s_zStat60sAbort, s_zStat60sArmed, s_zStat60sShortcut, p50Us / 1000.0,
				p99Us / 1000.0, s_zStat60sUsMax / 1000.0,
				s_zStat60sTotalUs ? s_zStat60sFloodUs * 100 / s_zStat60sTotalUs : 0, s_zStat60sFloods,
				runs ? static_cast<double>(s_zStat60sSettles) / runs : 0.0,
				runs ? static_cast<double>(s_zStat60sLegCalls) / runs : 0.0,
				runs ? static_cast<double>(s_zStat60sAdhoc) / runs : 0.0, s_zReachEvictions, s_zStat60sOracle,
				s_zStat60sStallMem, s_zStat60sStallOk);
			s_zStat60sRuns = s_zStat60sOk = s_zStat60sFail = s_zStat60sAbort = s_zStat60sArmed = s_zStat60sShortcut = 0;
			s_zStat60sOracle = s_zStat60sStallMem = s_zStat60sStallOk = 0;
			s_zStat60sLegCalls = s_zStat60sSettles = s_zStat60sAdhoc = s_zStat60sTotalUs = s_zStat60sFloodUs = 0;
			s_zStat60sFloods = 0;
			s_zStat60sUsMax = 0;
			s_zStat60sUs.clear();
		}
		// #144: walk desyncs (a failed step left the bot off its queue's line). Always logged, zeros
		// included. count = desyncs seen, retried = still on the line, the same walk re-queued (no
		// search; at most 3 bumps per blocking episode), cleared = queues dropped for a re-plan (at most 2 per bot per
		// 2 s window, the window doubling to 16 s at the same tile), replans = a fresh walk issued within
		// 2 s of a drop; cooldown = over that budget, left to stock; dropped = tracking abandoned (floor
		// change / teleport / foreign queue).
		{
			// #325: gate = desyncs on a scripted step-in cell (a storage-gated barrier / teleport
			// pushing the bot back), top = the most-hit such cell. Acceptance: gate ~0.
			std::string gateTop = "-";
			uint32_t gateTopN = 0;
			for (const auto& [gp, n] : walkDesync60sGateCells_) {
				if (n > gateTopN) {
					gateTopN = n;
					gateTop = fmt::format("({},{},{})x{}", gp.x, gp.y, gp.z, n);
				}
			}
			botlog::debug("[WALK_DESYNC] 60s count={} replans={} bots={} retried={} cleared={} cooldown={} dropped={} tracked={} gate={} gatebots={} gatecells={} gatetop={} fast={} "
				"gateBounce={} gateMaxRun={} gateAbandon={} gateAbandonTotal={}",
				walkDesync60sCount_, walkDesync60sReplans_, walkDesync60sBots_.size(), walkDesync60sRetried_,
				walkDesync60sCleared_, walkDesync60sCooldown_, walkDesync60sDropped_, walkTrack_.size(),
				walkDesync60sGate_, walkDesync60sGateBots_.size(), walkDesync60sGateCells_.size(), gateTop, walkDesync60sFast_,
				gateBounce60s_, gateBounceMaxRun60s_, gateAbandon60s_, gateAbandonTotal_);
			// #328 item 5: acceptance gateMaxRun <= GATE_BOUNCE_LIMIT (8) in every window.
			gateBounce60s_ = 0;
			gateBounceMaxRun60s_ = 0;
			gateAbandon60s_ = 0;
			std::erase_if(gateBounce_, [](const auto& kv) { return OTSYS_TIME() - kv.second.firstMs > GATE_BOUNCE_WINDOW_MS; });
			walkDesync60sGate_ = 0;
			walkDesync60sFast_ = 0;
			walkDesync60sGateBots_.clear();
			walkDesync60sGateCells_.clear();
			walkDesync60sCount_ = 0;
			walkDesync60sRetried_ = 0;
			walkDesync60sReplans_ = 0;
			walkDesync60sCleared_ = 0;
			walkDesync60sCooldown_ = 0;
			walkDesync60sDropped_ = 0;
			walkDesync60sLogged_ = 0;
			walkDesync60sBots_.clear();
			// Bounded housekeeping: a dropped queue that never got a new walk (the bot was already
			// within arrival range) and expired cooldowns.
			const int64_t nowMs = OTSYS_TIME();
			std::erase_if(walkDesyncAwaitReplan_, [nowMs](const auto& kv) { return nowMs - kv.second > 2000; });
			std::erase_if(walkDesyncLimit_, [nowMs](const auto& kv) { return nowMs - kv.second.windowStartMs > 60000; });
		}
		wakeStatsWindowStartMs_ = OTSYS_TIME();
	}

	// #30 passive spawn auto-claim sweep (5 s) + #96 danger summary (60 s). bot_learning.cpp.
	tickLearning(OTSYS_TIME());

	// Player spawn-claim sweep (~15s): expire 1h claims + auto-release on owner logout.
	// getPlayerByGUID(guid, false) only checks the in-memory online-players map (no DB hit).
	static int64_t s_lastClaimSweep = 0;
	// BOT_AMBIENT_ROAM: the hunt-engagement flag rides the same sweep, so it retires on exactly the
	// same terms as a claim — expiry or the owner going offline. Note the emptiness guard covers
	// BOTH maps: a player whose claim never resolved has a flag but no claim, and gating the sweep
	// on playerClaims_ alone would strand that flag until a real claim happened to exist.
	if ((!playerClaims_.empty() || !playerHuntEngaged_.empty()) && OTSYS_TIME() - s_lastClaimSweep > 15000) {
		s_lastClaimSweep = OTSYS_TIME();
		int64_t nowMs = OTSYS_TIME();
		for (auto it = playerHuntEngaged_.begin(); it != playerHuntEngaged_.end();) {
			const bool expired = nowMs >= it->second;
			const bool ownerOffline = (g_game().getPlayerByGUID(it->first, false) == nullptr);
			if (expired || ownerOffline) {
				botlog::debug("[BotEngine] [ROAM] hunt-flag cleared for guid={} reason={}",
					it->first, expired ? "expired" : "owner-offline");
				it = playerHuntEngaged_.erase(it);
			} else {
				++it;
			}
		}
		for (auto it = playerClaims_.begin(); it != playerClaims_.end();) {
			bool expired = nowMs >= it->second.expiresAt;
			bool ownerOffline = (g_game().getPlayerByGUID(it->second.guid, false) == nullptr);
			if (expired || ownerOffline) {
				botlog::debug("[BotEngine] CLAIM-RELEASE: script {} owner='{}' reason={}",
					it->second.scriptId, it->second.ownerName, expired ? "expired" : "owner-offline");
				it = playerClaims_.erase(it);
			} else {
				++it;
			}
		}
	}

	// Liveness diagnostics (2026-06-09): [POPULATION] log every 5 min.
	// Answers "where are all the bots?" Per-town breakdown by state. Tells us if
	// in-town bot density is high (so anchors near town should see them) or if
	// bots are mostly HUNTING (underground, invisible) or scattered.
	static int64_t s_lastPopulationLog = 0;
	if (OTSYS_TIME() - s_lastPopulationLog > 300000) {
		s_lastPopulationLog = OTSYS_TIME();
		std::string report = buildPopulationReport();
		botlog::debug("{}", report);
		// #121: the multi-line report above has no tag on its continuation lines, so nothing
		// downstream (journal greps, the harness's [TAG] parser) can see per-town TRAVEL. One
		// tagged line with the travelling bots per town (top 6) + the virtual-travel ceiling's
		// running total makes a travel sink a one-line check.
		std::unordered_map<uint32_t, uint32_t> travelByTown;
		for (const auto &b : bots_) {
			if (b.active && b.state == BotAIState::TRAVELING) travelByTown[b.townId]++;
		}
		std::vector<std::pair<uint32_t, uint32_t>> tv(travelByTown.begin(), travelByTown.end());
		std::sort(tv.begin(), tv.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
		std::string tvs;
		for (size_t i = 0; i < tv.size() && i < 6; i++) {
			tvs += fmt::format(" t{}={}", tv[i].first, tv[i].second);
		}
		botlog::debug("[POPULATION] travel_by_town(top6){} vtravelTimeouts={}", tvs, s_vtravelTimeoutCount);
		// In-game chat broadcast intentionally disabled: was spamming the admin
		// console every 5 min. Pull on demand via "/cavebot population". Journal
		// log above retained for server-side triage.
	}

	// Periodic state summary (every 5 min) — always logged regardless of verboseLog
	static int64_t s_lastStateSummary = 0;
	if (OTSYS_TIME() - s_lastStateSummary > 300000) {
		s_lastStateSummary = OTSYS_TIME();
		int idle = 0, dwell = 0, hunt = 0, travel = 0, combat = 0, party = 0, other = 0;
		int wrongZ = 0;
		int advStone = 0; // on an Adventurer's Stone trip (they show as IDLE above)
		auto& walkZ = getCityWalkZ();
		for (auto& b : bots_) {
			if (!b.active) continue;
			if (b.advStoneActive) advStone++;
			switch (b.state) {
				case BotAIState::IDLE: idle++; break;
				case BotAIState::DWELLING: dwell++; break;
				case BotAIState::HUNTING: hunt++; break;
				case BotAIState::TRAVELING: travel++; break;
				case BotAIState::COMBAT: case BotAIState::PK_ATTACK: case BotAIState::FLEEING: combat++; break;
				case BotAIState::PARTY: party++; break;
				default: other++; break;
			}
			auto wzIt = walkZ.find(b.townId);
			if (wzIt != walkZ.end() && b.currentPos.z != wzIt->second) wrongZ++;
		}
		botlog::info("[BotEngine] States: idle={} dwell={} hunt={} travel={} combat={} party={} | wrongZ={} | active={} advStone={}",
			idle, dwell, hunt, travel, combat, party, wrongZ, countActiveBots(), advStone);
		botlog::debug("[VISIT_STATS] house started={} arrived={} virtual={} cancelled={} carried={} | "
			"shrine started={} arrived={} virtual={} cancelled={} carried={}",
			visitStats_.houseStarted, visitStats_.houseArrived, visitStats_.houseArrivedVirtual,
			visitStats_.houseCancelled, visitStats_.houseCarried,
			visitStats_.shrineStarted, visitStats_.shrineArrived, visitStats_.shrineArrivedVirtual,
			visitStats_.shrineCancelled, visitStats_.shrineCarried);
		// #492: virtual house visits, this window. Acceptance: with nobody online starts > 0 across
		// several towns; every wake into a house produces a body action (train/bed/face/idle).
		{
			uint32_t inHouse = 0;
			for (const auto& [g, r] : s_houseRuns) {
				if (r.virtualBorn && r.phase == HousePhase::IDLE) inHouse++;
			}
			botlog::debug("[VHOUSE] 5m starts={} boot={} towns={} wakes={} beds={} trains={} faces={} held={} ends={} "
				"inHouseNow={} bedSleepersNow={}",
				vhouse5m_.starts, vhouse5m_.bootStarts, vhouse5m_.towns.size(), vhouse5m_.wakes, vhouse5m_.beds,
				vhouse5m_.trains, vhouse5m_.faces, vhouse5m_.held, vhouse5m_.ends, inHouse, bedSleepers_.size());
			vhouse5m_ = VHouseStats {};
		}

		// BOT_NAV_REALISM Phase 1: tick-phase distribution (acceptance signal). Steady-state home
		// for the histogram — guaranteed to have active bots here, unlike loadHuntData.
		botlog::debug("{}", buildTickPhaseHistogram());

		// BOT_NAV_REALISM Phase 10: human-jitter rates (aggregate — per-event logging would
		// spam at 500 bots). Counters reset each window so this reads as events/5min.
		// #289: how IDLE city routes ended. midRouteComplete = "complete" with the cursor short of the
		// last waypoint, the bug class; it must read 0.
		if (s_routeEndComplete + s_routeEndAbort + s_routeEndReroll > 0) {
			botlog::debug("[ROUTE_END] idle complete={} abort={} reroll={} midRouteComplete={} (per 5min)",
				s_routeEndComplete, s_routeEndAbort, s_routeEndReroll, s_routeEndMidRouteComplete);
			s_routeEndComplete = 0;
			s_routeEndAbort = 0;
			s_routeEndReroll = 0;
			s_routeEndMidRouteComplete = 0;
		}
		// #288: hunt-route obstacles crossed with the real handlers vs not ([OBSTACLE] per attempt).
		if (s_elev5mRides + s_elev5mWaits + s_elev5mWalks + s_elev5mTimeouts + s_elev5mAbsent + s_elev5mStandWaits + s_elev5mSkipped > 0) {
			botlog::debug("[ELEVATOR] summary rides={} flips={} waits={} standWaits={} walks={} timeouts={} absent={} dupSkipped={} (per 5min)",
				s_elev5mRides, s_elev5mFlips, s_elev5mWaits, s_elev5mStandWaits, s_elev5mWalks, s_elev5mTimeouts, s_elev5mAbsent, s_elev5mSkipped);
			s_elev5mRides = s_elev5mFlips = s_elev5mWaits = s_elev5mWalks = 0;
			s_elev5mTimeouts = s_elev5mAbsent = s_elev5mStandWaits = s_elev5mSkipped = 0;
		}
		if (s_obstacleOk + s_obstacleFail > 0) {
			botlog::debug("[OBSTACLE] summary ok={} fail={} (per 5min)", s_obstacleOk, s_obstacleFail);
			s_obstacleOk = 0;
			s_obstacleFail = 0;
		}
		// #368 item 3: movable blockers pushed / routed round / met again after routing (acceptance: fail=0).
		if (s_moveBlocker5mPush + s_moveBlocker5mRoute + s_moveBlocker5mFail > 0) {
			botlog::debug("[MOVE_BLOCKER] summary push={} route={} fail={} avoided={} (per 5min)", s_moveBlocker5mPush,
				s_moveBlocker5mRoute, s_moveBlocker5mFail, s_moveBlockerAvoid.size());
		}
		s_moveBlocker5mPush = s_moveBlocker5mRoute = s_moveBlocker5mFail = s_moveBlocker5mLogged = 0;
		// #31: pushable monsters dragged aside (acceptance: ok close to issued; fail = a drag the core refused).
		if (s_creaturePush5mIssued + s_creaturePush5mNoTile > 0) {
			botlog::debug("[CREATURE_PUSH] summary issued={} ok={} fail={} noTile={} lure={} pending={} (per 5min)", s_creaturePush5mIssued,
				s_creaturePush5mOk, s_creaturePush5mFail, s_creaturePush5mNoTile, s_creaturePush5mLure, s_creaturePushPending.size());
		}
		s_creaturePush5mIssued = s_creaturePush5mOk = s_creaturePush5mFail = s_creaturePush5mNoTile = s_creaturePush5mLure = 0;
		s_creaturePush5mLogged = 0;
		if (s_jitterDwellCount > 0 || s_jitterUturnCount > 0 || s_jitterRerollCount > 0) {
			botlog::debug("[JITTER] dwell={} uturn={} midRouteReroll={} (per 5min)",
				s_jitterDwellCount, s_jitterUturnCount, s_jitterRerollCount);
			s_jitterDwellCount = 0;
			s_jitterUturnCount = 0;
			s_jitterRerollCount = 0;
		}
		// BOT_NAV_REALISM Phase 8 increment 3: which teleport fallbacks actually fire, and how
		// often. This is the KPI increment 4 (routing recovery sites through the graph) moves.
		if (!teleportSites_.empty()) {
			std::vector<std::pair<std::string, uint32_t>> sites(teleportSites_.begin(), teleportSites_.end());
			std::sort(sites.begin(), sites.end(),
				[](const auto& a, const auto& b) { return a.second > b.second; });
			std::string line;
			uint32_t total = 0;
			for (const auto& [site, n] : sites) {
				total += n;
				if (line.size() < 400) {
					line += fmt::format(" {}={}", site, n);
				}
			}
			botlog::debug("[NAV_TELEPORT_FALLBACK] total={} sites={} |{} (per 5min)",
				total, sites.size(), line);
			teleportSites_.clear();
		}
		// #391: engine teleports drop the bot's walk. staleAfterTp must stay 0 (a dead queue on a landing
		// tile); residual should too (a walk queued by the landing tile itself).
		if (tpWalk5m_.teleports + tpWalk5m_.staleClears > 0) {
			const auto& tw = tpWalk5m_;
			botlog::debug("[TP_WALK] teleports={} dropped={} steps={} pauses={} residual={} staleClears={} staleAfterTp={} (per 5min)",
				tw.teleports, tw.dropped, tw.steps, tw.pauses, tw.residual, tw.staleClears, tw.staleAfterTp);
			tpWalk5m_ = TpWalkStats {};
		}
		// BOT_NAV_REALISM Phase 8: multi-hop city routes served (each one is a teleport avoided).
		if (s_arriveDepotCount + s_arriveTempleCount + s_arriveShopCount + s_arriveOtherCount > 0) {
			botlog::debug("[ARRIVE] depot={} temple={} shop={} other={} fellBackToDepot={}",
				s_arriveDepotCount, s_arriveTempleCount, s_arriveShopCount, s_arriveOtherCount,
				s_arriveFallbackCount);
			s_arriveDepotCount = s_arriveTempleCount = s_arriveShopCount = 0;
			s_arriveOtherCount = s_arriveFallbackCount = 0;
		}
		if (s_routeSpliceRoutes > 0) {
			botlog::debug("[SPLICE] {} route(s) spliced, {} waypoint(s) removed",
				s_routeSpliceRoutes, s_routeSpliceWpsSaved);
		}
		if (s_graphMultiHopCount > 0) {
			botlog::debug("[GRAPH] multiHopRoutes={} avgLegs={} (per 5min)",
				s_graphMultiHopCount, s_graphHopSum / s_graphMultiHopCount);
			s_graphMultiHopCount = 0;
			s_graphHopSum = 0;
		}
		// TRUE MULTI-FLOOR: z-route planner engagement + hop outcomes. planFail
		// counts fallbacks to the legacy greedy scan (graph had no route);
		// hopFail counts blacklist events (bad edge quarantined + replanned).
		if (s_zPlanOk > 0 || s_zPlanFail > 0 || s_zHopOk > 0 || s_zHopFail > 0 || s_legWideOk > 0 || s_legWideFail > 0) {
			botlog::debug("[ZROUTE] planOk={} planFail={} hopOk={} hopFail={} legWalks={} legWide={}/{} portals={} blacklisted={} "
				"unplannedHops={} (per 5min; unplannedHops cumulative, #213)",
				s_zPlanOk, s_zPlanFail, s_zHopOk, s_zHopFail, s_zLegWalks, s_legWideOk, s_legWideOk + s_legWideFail,
				zGraph_.size(), s_zPortalBlacklist.size(), s_fcUnplannedHops);
			s_legWideOk = 0;
			s_legWideFail = 0;
			s_zPlanOk = 0;
			s_zPlanFail = 0;
			s_zHopOk = 0;
			s_zHopFail = 0;
			s_zLegWalks = 0;
		}
		// BOT_HUNT_ENTRY_AND_TELEPORT_SAFETY Phase 3/4 engagement. Aggregated here because the
		// per-event detail goes through castLog, which is cast-viewer gated and so invisible
		// for the population at large. lastResort should stay 0 — anything else means the
		// spiral/temple/login tail ran out of options and a bot was placed on a bad tile.
		if (s_tpSafeRepairs > 0 || s_tpSafeRewinds > 0 || s_tpSafeRefused > 0
			|| s_tpSafeLastResort > 0 || s_tpSafeWakeRepairs > 0 || s_tpSafeFormationRepairs > 0) {
			botlog::debug("[TPSAFE] repairs={} rewinds={} refused={} wake={} formation={} lastResort={} (per 5min)",
				s_tpSafeRepairs, s_tpSafeRewinds, s_tpSafeRefused,
				s_tpSafeWakeRepairs, s_tpSafeFormationRepairs, s_tpSafeLastResort);
			s_tpSafeRepairs = 0;
			s_tpSafeRewinds = 0;
			s_tpSafeRefused = 0;
			s_tpSafeWakeRepairs = 0;
			s_tpSafeFormationRepairs = 0;
			s_tpSafeLastResort = 0;
		}
		// BOT_NAV_REALISM Phase 4b: route phase desync engagement. `suppressed` counts entries
		// the quest / discontinuity guards refused to scatter — without it a working guard is
		// indistinguishable from desync being switched off.
		if (s_desyncScattered > 0 || s_desyncSuppressed > 0
		    || s_desyncNearMatched > 0 || s_desyncNearNone > 0) {
			botlog::debug("[DESYNC] scattered={} avgPhasePct={} suppressed={} nearMatched={} nearNone={} (per 5min)",
				s_desyncScattered,
				s_desyncScattered > 0 ? s_desyncPhaseSumPct / s_desyncScattered : 0,
				s_desyncSuppressed, s_desyncNearMatched, s_desyncNearNone);
			s_desyncScattered = 0;
			s_desyncPhaseSumPct = 0;
			s_desyncSuppressed = 0;
			s_desyncNearMatched = 0;
			s_desyncNearNone = 0;
		}
		// BOT_NAV_REALISM Phase 7: lane-offset engagement (headless verification signal).
		if (s_laneOffsetUsed > 0 || s_laneCenterFallback > 0) {
			const uint32_t laneTotal = s_laneOffsetUsed + s_laneCenterFallback;
			botlog::debug("[LANE] offsetUsed={} centerFallback={} ({}% lane) reserveClash={} (per 5min)",
				s_laneOffsetUsed, s_laneCenterFallback,
				laneTotal > 0 ? (s_laneOffsetUsed * 100 / laneTotal) : 0, s_laneReserveClash);
			s_laneOffsetUsed = 0;
			s_laneCenterFallback = 0;
			s_laneReserveClash = 0;
		}

		// Reroll outcome summary
		if (s_rerollTotal > 0) {
			// Outcome counters SUM TO total by construction -- every terminal path in
			// doActivityReroll increments exactly one. If accounted != total, a path was added
			// without a counter; that is a bug, and saying so here is cheaper than rediscovering
			// it from a distribution that quietly stopped adding up.
			const uint32_t accounted = s_rerollDwell + s_rerollPoi + s_rerollPoiFail
				+ s_rerollHunt + s_rerollHuntFail + s_rerollParty + s_rerollPartyFail
				+ s_rerollTravel + s_rerollCityWalk + s_rerollTravelFail + s_rerollRoundingTail;
			botlog::debug("[BotEngine] REROLL:{} total={} accounted={} | dwell={} poi={} poiFail={} "
				"hunt={} huntFail={} party={} partyFail={} travel={} cityWalk={} travelFail={} "
				"roundTail={} | ineligible: hunt={} party={} pz={}",
				activityTableStatusSuffix(),
				s_rerollTotal, accounted,
				s_rerollDwell, s_rerollPoi, s_rerollPoiFail,
				s_rerollHunt, s_rerollHuntFail, s_rerollParty, s_rerollPartyFail,
				s_rerollTravel, s_rerollCityWalk, s_rerollTravelFail, s_rerollRoundingTail,
				s_rerollIneligHunt, s_rerollIneligParty, s_rerollIneligPz);
			if (accounted != s_rerollTotal) {
				botlog::warn("[BotEngine] REROLL: {} of {} rerolls unaccounted -- a terminal "
					"path is missing its counter", s_rerollTotal - accounted, s_rerollTotal);
			}
			s_rerollTotal = s_rerollDwell = s_rerollPoi = s_rerollPoiFail = 0;
			s_rerollHunt = s_rerollHuntFail = s_rerollTravel = s_rerollTravelSame = s_rerollCityWalk = 0;
			s_rerollParty = s_rerollPartyFail = s_rerollTravelFail = s_rerollRoundingTail = 0;
			s_rerollIneligHunt = s_rerollIneligParty = s_rerollIneligPz = 0;
		}

		// Detailed IDLE diagnostic — log first 10 IDLE bots with blocking reason
		int idleDiag = 0;
		int idleHuntCD = 0, idleHasWalk = 0, idleFollowRoute = 0, idleHuntSet = 0, idleTravelSet = 0, idleStopCD = 0, idleRerollCD = 0;
		int idleWalking = 0, idleDepot = 0, idleDepotReroll = 0, idlePending = 0, idleFc = 0, idlePendingNoWalk = 0;
		for (auto& b : bots_) {
			if (!b.active || b.state != BotAIState::IDLE) continue;
			bool huntCD = b.huntCooldownUntil > OTSYS_TIME();
			bool rerollCD = b.nextRerollTime > OTSYS_TIME();
			if (huntCD) idleHuntCD++;
			if (b.hasWalkTarget) idleHasWalk++;
			if (b.followingCityRoute) idleFollowRoute++;
			if (b.huntScriptId > 0) idleHuntSet++;
			if (b.travelDestTownId > 0) idleTravelSet++;
			if (b.stopCooldownUntil > OTSYS_TIME()) idleStopCD++;
			if (rerollCD) idleRerollCD++;
			auto p = b.getPlayer();
			if (p && !p->listWalkDir.empty()) idleWalking++;
			if (b.hasDepotTarget) idleDepot++;
			if (s_depotLockerRerollTime.count(b.guid)) idleDepotReroll++;
			if (!b.pendingNavDest.empty()) idlePending++;
			if (!b.pendingNavDest.empty() && !b.hasWalkTarget && !b.followingCityRoute) idlePendingNoWalk++;
			if (b.fcState != FloorChangeState::NONE) idleFc++;
			if (idleDiag < 5) {
				const std::string& name = b.name;
				int walkQ = p ? static_cast<int>(p->listWalkDir.size()) : 0;
				botlog::debug("[BotEngine] IDLE_DIAG: {} town={} z={} walkZ={} huntCD={}s rerollCD={}s hasWalk={} route={} walkQ={} depot={} fc={}",
					name, b.townId, b.currentPos.z,
					walkZ.count(b.townId) ? walkZ.at(b.townId) : 0,
					huntCD ? (b.huntCooldownUntil - OTSYS_TIME()) / 1000 : 0,
					rerollCD ? (b.nextRerollTime - OTSYS_TIME()) / 1000 : 0,
					b.hasWalkTarget ? 1 : 0, b.followingCityRoute ? 1 : 0,
					walkQ, b.hasDepotTarget ? 1 : 0, static_cast<int>(b.fcState));
			}
			idleDiag++;
		}
		if (idle > 0) {
			// #480: idleStuckTotal / orphanNavTotal are cumulative since engine load (checkIdleStuck,
			// doActivityReroll's orphan clear); pendingNoWalk = IDLE with a city-route key and no walk.
			botlog::debug("[BotEngine] IDLE_SUMMARY: huntCD={} hasWalk={} route={} walking={} depot={} depotReroll={} pending={} fc={} rerollCD={} | unblocked={} pendingNoWalk={} idleStuckTotal={} orphanNavTotal={}",
				idleHuntCD, idleHasWalk, idleFollowRoute, idleWalking, idleDepot, idleDepotReroll, idlePending, idleFc, idleRerollCD,
				idle - idleHuntCD - idleHasWalk - idleFollowRoute - idleWalking - idleDepot - idleDepotReroll - idlePending - idleFc - idleRerollCD,
				idlePendingNoWalk, s_idleStuckFired, s_rerollOrphanNav);
		}

		// 2026-05-27: temple-accumulation diagnostic. User reported bots clustering
		// in Ab'Dendriel temple (and likely other temples) after hibernation cycles.
		// Iterates all active bots (incl hibernated, who keep b.active=true), counts
		// per-town those within 15 tiles XY + 1 z of their town's temple position.
		// Reports towns with >=3 clustered bots so we can correlate clusters with the
		// "many bots in same area" lag observed when teleporting in.
		std::unordered_map<uint32_t, std::pair<int, int>> templeBots; // townId -> (awakeCount, hibCount)
		for (auto& b : bots_) {
			if (!b.active) continue;
			auto town = g_game().map.towns.getTown(b.townId);
			if (!town) continue;
			auto tpos = town->getTemplePosition();
			int32_t dx = std::abs(static_cast<int32_t>(b.currentPos.x) - static_cast<int32_t>(tpos.x));
			int32_t dy = std::abs(static_cast<int32_t>(b.currentPos.y) - static_cast<int32_t>(tpos.y));
			int32_t dz = std::abs(static_cast<int32_t>(b.currentPos.z) - static_cast<int32_t>(tpos.z));
			if (dx <= 15 && dy <= 15 && dz <= 1) {
				auto& counts = templeBots[b.townId];
				if (b.hibernated) counts.second++;
				else counts.first++;
			}
		}
		for (auto& [townId, counts] : templeBots) {
			int total = counts.first + counts.second;
			if (total >= 3) {
				auto town = g_game().map.towns.getTown(townId);
				auto tpos = town ? town->getTemplePosition() : Position(0,0,0);
				botlog::debug("[TEMPLE_ACCUM] town={} ({}) temple=({},{},{}) within15: awake={} hib={} total={}",
					townId, town ? town->getName() : "?", tpos.x, tpos.y, tpos.z,
					counts.first, counts.second, total);
			}
		}
	}

	// Auto-toggle verboseLog based on cast viewers (every ~5s = 50 ticks)
	static uint32_t s_viewerCheckCounter = 0;
	if (++s_viewerCheckCounter >= 50) {
		s_viewerCheckCounter = 0;
		for (auto& bot : bots_) {
			if (!bot.active) continue;
			if (bot.verboseLogManual) continue; // don't override manual setting

			auto player = bot.getPlayer();
			if (!player) continue;

			// REAL viewers only: a perf-harness probe bot must never switch the debug
			// firehose on for itself -- the journal I/O would dominate the very tick it
			// exists to measure. See Player::getRealCastViewerCount.
			bot.verboseLog = (player->getRealCastViewerCount() > 0);
		}
	}

	// Periodic cleanup of failed door cooldowns (every ~60s)
	static int64_t s_lastDoorCleanup = 0;
	if (OTSYS_TIME() - s_lastDoorCleanup > 60000) {
		s_lastDoorCleanup = OTSYS_TIME();
		std::erase_if(s_failedDoors, [](const auto& pair) {
			return OTSYS_TIME() - pair.second > DOOR_RETRY_COOLDOWN_MS;
		});
	}

	// Wake stagger decay: one decrement per tick. Combined with per-wake increment in
	// wakeBot, this caps the spread of post-wake quiet periods at WAKE_STAGGER_CAP ticks.
	if (recentWakeStagger_ > 0) {
		recentWakeStagger_--;
	}

	// ---- BOT_NAV_REALISM Phase 6: awake-tick budget ----
	// Closed-loop throttle driven by the SAME tickBody EWMA the virtual sim already uses. Under
	// dispatcher load, cap how many UNOBSERVED awake bots run their AI state machine per tick.
	// Adapted from playerbots' DETAILED_MOVE_ACTIVITY gate (pathfinding is disabled outright for
	// bots no player is near) and the living-universe budgeted scheduler (observed flights always
	// processed, everything else credit-limited).
	//
	// Two properties make this safe:
	//  * OBSERVED bots are exempt at EVERY tier — a real player or cast viewer on screen means the
	//    bot behaves at full fidelity, so nothing a human can see is ever degraded.
	//  * A deferred bot is NOT frozen: it keeps walking its committed listWalkDir (the server's
	//    walk scheduler drives that, not this loop), so deferral only postpones its next DECISION.
	// Fairness: Phase 1 guid-phased tickCounter already decorrelates WHICH bots come due on a
	// given tick, so the budget is handed to a rotating subset rather than always the same
	// low-index bots.
	int32_t aiBudgetRemaining = INT32_MAX;
	bool budgetTierActive = false;
	if (g_configManager().getBoolean(BOT_AWAKE_BUDGET_ENABLE)) {
		if (s_loadEwmaMs >= 60.0) {
			aiBudgetRemaining = g_configManager().getNumber(BOT_AWAKE_PATHFIND_PER_TICK_HIGH);
			budgetTierActive = true;
		} else if (s_loadEwmaMs >= 30.0) {
			aiBudgetRemaining = g_configManager().getNumber(BOT_AWAKE_PATHFIND_PER_TICK_MID);
			budgetTierActive = true;
		}
	}
	uint32_t budgetDeferred = 0, budgetServed = 0, budgetObservedExempt = 0;

	// Pending bed logouts (aborts, surplus, hibernated mid-walk), own 1 s timer, independent of
	// the population pass and its early returns.
	tickBedLogouts(OTSYS_TIME());
	// #102 realism: bed sleepers (hibernate the ones that lay down, wake the ones whose sleep ended).
	tickRealismTimers();

	// #101/#40: one BotDiag per bots_ slot. Grows only when the population did, so the per-bot
	// recording below (noteBotCost in processBot's timer, whyBegin in the planners) never allocates.
	if (botDiag_.size() < bots_.size()) [[unlikely]] {
		botDiag_.resize(bots_.size());
	}
	botCostTickWorstUs_ = 0;
	botCostTickWorstGuid_ = 0;

	uint32_t deactivatedThisTick = 0;
	int jitter_awakeCount = 0;
	int jitter_hibCount = 0;
	const uint64_t perf_botLoopStartUs = botMonoUs();
	for (auto& bot : bots_) {
		if (!bot.active) continue;
		// Hibernated bots have active=true (so the scheduler treats them as in-population
		// and doesn't try to re-activate them) but are skipped by tick + heal entirely
		// because their Player object is destroyed.
		if (bot.hibernated) { jitter_hibCount++; continue; }
		jitter_awakeCount++;
		bot.tickCounter++;

		// Debug stream: heartbeat snapshot + pending-cast verification (gated on per-bot flag).
		// Hash lookup is O(1); when debug is off the early-return is ~30ns.
		if (auto* dcfg = getDebugCfg(bot.guid)) {
			// Always process pending post-cast first so spell-impact frames are timely
			if (dcfg->pending.active) {
				dbgEmitPostCastIfDue(bot);
			}
			int64_t now = OTSYS_TIME();
			if (now - dcfg->lastSnapshot >= dcfg->snapshotMs) {
				dbgEmitHeartbeat(bot, *dcfg);
				dcfg->lastSnapshot = now;
			}
			dcfg->lastBotTickTime = now;
		}

		// A resident does none of what follows. It walks at the engine's pace and stands at a slow one.
		if (bot.resident) {
			if (bot.wakeQuietTicks > 0) {
				bot.wakeQuietTicks--;
			} else if (!bot.aiPaused || dyingBots_.contains(bot.guid)) {
				const bool fights = isFighting(bot);
				if (fights && bot.tickCounter % TICK_FREQ_HEAL == 0) {
					efficiencySample(bot);
					maybeNeedPotion(bot);
					doHealing(bot);
				}
				if (const auto r = residents_.find(bot.guid); (r != residents_.end() && !r->second.path.empty()) || bot.tickCounter % (fights ? TICK_FREQ_COMBAT : 5) == 0) {
					processBot(bot);
				}
			}
			continue;
		}

		// Healing runs at a fixed 200ms regardless of state tick rate (tick() is a
		// cycleEvent(100) — game.cpp restartBotTickLoop — and TICK_FREQ_HEAL is 2).
		// Heal stays active even when aiPaused — bots in spawns would die otherwise.
		if ((bot.tickCounter % TICK_FREQ_HEAL) == 0 && !s_testNoDefense.contains(bot.guid)) {
			efficiencySample(bot);
			// #187: a potion first (its own exhaust, like a second hotkey), so the heal spell
			// below can pay with the mana it just gave.
			maybeNeedPotion(bot);
			maybeDangerGear(bot); // #515 r3: SSA / might ring in the Soul War spawns
			doHealing(bot);
			maybeMonkUpkeep(bot); // #197: Serene telemetry, virtue, gang squad heal (no-op unless monk)

			// BOT_SUPPLY_REALISM. Deliberately HERE and not in processBot: processBot
			// early-returns on the death-pause window, on every floor change, and on the whole
			// AdvStone trip, so hooking it there would silently skip potions/food during
			// exactly the situations they are supposed to cover ("any time the bot is awake").
			// This loop has already skipped !active and hibernated bots above, so the
			// awake-only gate comes for free. Rune crafting and support spells share the slot
			// and do their own state tests internally — covering every awake state structurally
			// beats enumerating them, which is how an earlier per-state design missed TRAVELING.
			maybeUseSupplies(bot);
			maybeDropFlasks(bot); // #187
			// Must precede both consumers: the rune gate reads this clock, and this is the only
			// slot that runs for every awake bot in EVERY state, which is what a stationary
			// clock needs (see updateIdleStationaryClock's header).
			updateIdleStationaryClock(bot);
			// Rune crafting: idle >10s or fishing. Support spells: everywhere but hunting,
			// walking included. Chained so at most ONE spell is cast per bot per slot — both can
			// legitimately be eligible at once (an idle bot, or one standing at a fishing spot),
			// and a bot conjuring and hasting in the same 200ms reads as a script, not a player.
			if (!maybeCraftRunes(bot)) {
				maybeSupportSpell(bot);
			}
			// Ice fishing is DRIVEN here and only HELD in followWaypoints. Driving it from the
			// follower instead looked natural — that is where the bot must be stopped from
			// advancing — but the follower is not called in every state that can own a session:
			// an IDLE bot started via `/cavebot icefish` never calls it at all, and doHuntPatrol
			// early-returns before it whenever a monster is targeted. The session then froze
			// instead of progressing (observed live: session open, casts=0, hole untouched).
			// This slot runs for every awake bot regardless of state, which is the same reason
			// the supply hooks above live here.
			tickIceFishSession(bot);

			// Periodic mana restoration — restore to max when below 50% (PvE only). #187: legacy
			// only (botManaPotionEnable=false); this was the 30-50 % -> 100 % jump a camera saw.
			auto manaPlayer = legacyManaRefill() ? bot.getPlayer() : nullptr;
			if (manaPlayer) {
				uint32_t mana = manaPlayer->getMana();
				uint32_t maxMana = manaPlayer->getMaxMana();
				if (maxMana > 0 && mana * 100 / maxMana < 50) {
					bool inPvP = bot.attackerId > 0 && g_game().getPlayerByID(bot.attackerId) != nullptr;
					if (!inPvP) {
						manaPlayer->mana = maxMana;
						g_game().addPlayerMana(manaPlayer);
					}
				}
			}
		}

		// #69: the trade window (bot_trade.cpp). Before the aiPaused gate so a pinned/paused bot still
		// answers a trade; the fast path is one tradeState read.
		if ((bot.tickCounter % TICK_FREQ_HEAL) == 0) {
			tickTrade(bot);
		}

		// Skip the AI state machine; the heal above still runs. A bot that died while paused still needs its
		// re-login step in tickBot, or it stays offline for as long as the pause lasts.
		if (bot.aiPaused && !dyingBots_.contains(bot.guid)) continue;

		// #69: an open trade holds the bot in place (no walk, no reroll) until it ends; any damage,
		// combat or PZ lock ends it first (driveTradeSession).
		if (tradeHoldsBot(bot.guid)) continue;

		// #104: a deferred rescue teleport owns the bot until it can jump unseen (heal still ran).
		if (!pendingRescues_.empty() && tickPendingRescue(bot)) continue;

		// Wake-stagger gate: freshly-woken bots skip AI for N ticks (heal already ran).
		// Spreads the post-wake AI burst across multiple dispatcher windows so 13
		// simultaneous A* + Spectators::find calls don't stall the dispatcher.
		// BOT_LIVENESS (2026-06-13): when the quiet window EXPIRES this tick, run the
		// first AI tick IMMEDIATELY (skip the isTickDue phase wait that otherwise adds
		// up to TICK_FREQ*100ms of extra dead time -- the engine ticks at 100ms, see
		// Game::botStartTickLoop's cycleEvent(100); the old "200ms" here was stale) and reset so
		// the NEXT AI tick lands a full normal interval later (no off-cadence double-
		// fire). The quiet SPREAD above (still 3..32 for mass wakes) remains the
		// anti-cascade mechanism; this only removes the post-quiet jitter.
		if (bot.wakeQuietTicks > 0) {
			if (--bot.wakeQuietTicks > 0) {
				continue;  // still quiet
			}
			// guid-phased (Phase 1): the fall-through still forces the immediate first AI tick;
			// this value only sets the SUBSEQUENT cadence phase so woken bots don't collide.
			// (Without this, every wake — the dominant runtime lifecycle event — re-zeroed the
			// phase and silently undid the activate-site phasing within minutes of churn.)
			bot.tickCounter = botInitialTickPhase(bot.guid);
			// fall through to processBot (skip the isTickDue check this once)
		} else if (!isTickDue(bot)) {
			continue;
		}

		// Phase 6 budget gate (see the block above tick's bot loop). Only bites when the load
		// tier is active AND the bot is unobserved.
		if (budgetTierActive) {
			auto budgetPlayer = bot.getPlayer();
			if ((budgetPlayer && botWalkObserved(bot, budgetPlayer)) || (!s_evFastTickUntil.empty() && s_evFastTickUntil.contains(bot.guid))) {
				budgetObservedExempt++; // never throttled — a human can see this bot (#feast-wins: or it is in a live feast round)
			} else if (aiBudgetRemaining <= 0) {
				budgetDeferred++;
				continue; // keeps walking its committed path; only the next decision is delayed
			} else {
				aiBudgetRemaining--;
				budgetServed++;
			}
		}

		bool wasBotActive = bot.active;
		// BOT_TEST_HARNESS: per-bot AI wall time + post-wake first-act latency, for WATCHED bots
		// only. Unwatched bots pay the single mask load in audFor and nothing else.
		if (audNamed(AUD_PROBE | AUD_WAKE, bot.guid)) [[unlikely]] {
			auditWakeFirstAct(bot);
			const uint64_t audT0 = botMonoUs();
			processBot(bot);
			s_audBot[bot.guid].tickUs = static_cast<int64_t>(botMonoUs() - audT0);
		} else {
			// #125: first_act for `watch *` wakes (named watches take the branch above).
			if (s_audFirstActPending > 0) [[unlikely]] {
				auditWakeFirstAct(bot);
			}
			processBot(bot);
		}
		if (wasBotActive && !bot.active) {
			deactivatedThisTick++;
		}
	}
	// PERF HARNESS: wall cost of the whole per-bot loop. Stamped here rather than via an RAII
	// scope because the loop body has many `continue` paths and the for-statement itself is the
	// thing being measured.
	const int64_t perf_botLoopUs = static_cast<int64_t>(botMonoUs() - perf_botLoopStartUs);

	// Phase 6 telemetry — only when the throttle actually engaged.
	if (budgetDeferred > 0) {
		static int64_t s_lastBudgetLog = 0;
		if (OTSYS_TIME() - s_lastBudgetLog > 30000) {
			s_lastBudgetLog = OTSYS_TIME();
			botlog::debug("[BUDGET] tier={} ewma={:.1f}ms served={} deferred={} observedExempt={}",
				s_loadEwmaMs >= 60.0 ? "high" : "mid", s_loadEwmaMs,
				budgetServed, budgetDeferred, budgetObservedExempt);
		}
	}

	if (deactivatedThisTick > 0) {
		botlog::debug("[BotEngine] {} bots auto-deactivated this tick", deactivatedThisTick);
	}

	// Flush buffered navigation events to database
	int64_t jitter_fneStart = botMonoMs();
	flushNavEvents();
	int64_t jitter_fneMs = botMonoMs() - jitter_fneStart;

	// BOT_TEST_HARNESS Phase 2: audit stream. Off = one generation poll + one mask test. On =
	// watched-bot state diff / probe, the 10 s census, then ONE synchronous write to the
	// main-binary sink. Inside the measured body on purpose: its cost must show in perf-gate.
	auditTick();

	// #224: one slice (Z_ADMIN_SLICE_MS) of a running admin nav job (zparity, zoracle, zpass parity,
	// zstat census, zbench). Last, so bot work keeps its priority; inside the measured body. Free
	// when no job runs (one pointer test).
	if (zJob_) {
		zJobTick();
	} else if (townPickJob_.active || !townPickQueue_.empty()) {
		// #389 round 5: one slice (TOWN_PICK_SLICE_MS) of the queued town-pick search. Same place and
		// priority as the admin jobs, and never in the same tick as one.
		townPickJobTick();
	}

	// JITTER DIAGNOSTIC: log if tick body or gap-since-last-tick exceeds threshold.
	// Body breakdown: vt=virtualTick, fne=flushNavEvents, awake/hib = bot population.
	// If body=0 and the sum of these phases is also ~0, the cost is OUTSIDE the bot tick.
	int64_t jitter_tickEnd = botMonoMs();
	int64_t jitter_tickBody = jitter_tickEnd - jitter_tickStart;
	s_lastTickEnd = jitter_tickEnd;

	// ---- PERF HARNESS: fold this tick into the measurement window ----
	// Everything here is arithmetic on values the tick already computed, plus one CPU-clock
	// read, so the instrument costs far less than the noise it measures.
	{
		auto& perf = botPerf_;
		perf.ticks++;
		const int64_t bodyCpuUs = static_cast<int64_t>(botThreadCpuUs() - perf_cpuStartUs);
		perf.bodyWall.addUs(jitter_tickBody * 1000);
		perf.bodyCpu.addUs(bodyCpuUs);
		perf.gapWall.addUs(jitter_tickGap * 1000);
		perf.virtualTickWall.addUs(jitter_virtualTickMs * 1000);
		perf.flushNavWall.addUs(jitter_fneMs * 1000);
		perf.phase[static_cast<size_t>(BotTickPhase::VirtualTick)].addUs(jitter_virtualTickMs * 1000);
		perf.phase[static_cast<size_t>(BotTickPhase::FlushNavEvents)].addUs(jitter_fneMs * 1000);
		perf_phaseUs[static_cast<size_t>(BotTickPhase::VirtualTick)] = jitter_virtualTickMs * 1000;
		perf_phaseUs[static_cast<size_t>(BotTickPhase::FlushNavEvents)] = jitter_fneMs * 1000;
		perf.phase[static_cast<size_t>(BotTickPhase::BotLoop)].addUs(perf_botLoopUs);
		perf_phaseUs[static_cast<size_t>(BotTickPhase::BotLoop)] = perf_botLoopUs;

		perf.budgetServed += budgetServed;
		perf.budgetDeferred += budgetDeferred;
		perf.budgetObservedExempt += budgetObservedExempt;
		if (jitter_tickBody > 150) { perf.tickSlowCrossings++; }
		if (jitter_tickGap > 500) { perf.gapSlowCrossings++; }

		// Worst-tick register: which phase dominated this tick's wall time.
		size_t domIdx = 0;
		for (size_t i = 1; i < static_cast<size_t>(BotTickPhase::COUNT); i++) {
			if (perf_phaseUs[i] > perf_phaseUs[domIdx]) { domIdx = i; }
		}
		perf.noteWorst(jitter_tickBody, bodyCpuUs / 1000, static_cast<uint8_t>(domIdx),
			perf_phaseUs[domIdx] / 1000, static_cast<uint32_t>(jitter_awakeCount));

		// Gauges at ~1Hz. Cheap, and the harness needs the population shape a window ran under
		// to know whether two runs are even comparable.
		if (jitter_tickEnd - perf.lastGaugeMs >= 1000) {
			perf.lastGaugeMs = jitter_tickEnd;
			perf.gaugeAwake = static_cast<uint32_t>(jitter_awakeCount);
			perf.gaugeHibernated = static_cast<uint32_t>(jitter_hibCount);
			perf.gaugeAnchors = static_cast<uint32_t>(currentAnchors_.size());
			perf.gaugeProbes = static_cast<uint32_t>(s_probeBots.size());
			uint32_t realPlayers = 0;
			for (const auto& [pid, pl] : g_game().getPlayers()) {
				if (pl && !pl->isBotPlayer()) { realPlayers++; }
			}
			perf.gaugeRealPlayers = realPlayers;
		}
	}

	// PERF_INVESTIGATION_2026-05-24 Phase A: update tickBody EWMA for next tick's
	// virtual-sim budget computation. α=0.3 single-pole filter. A single 150ms tick
	// raises EWMA by ~45ms above baseline; recovery to baseline takes ~3-4 ticks.
	{
		constexpr double LOAD_EWMA_ALPHA = 0.3;
		s_loadEwmaMs = LOAD_EWMA_ALPHA * static_cast<double>(jitter_tickBody)
			+ (1.0 - LOAD_EWMA_ALPHA) * s_loadEwmaMs;
	}

	// Starvation telemetry. Deferral is what protects tiers 1-2; a climbing STREAK means a bot is
	// being starved rather than paced -- the "bots look frozen" case, visible as a number here.
	if (s_zPlanDeferrals > 0 && OTSYS_TIME() - s_zPlanDeferLogMs > 30000) {
		s_zPlanDeferLogMs = OTSYS_TIME();
		// Prune first, then report: an entry is only cleared when its bot's plan passes the gate,
		// so hibernated bots would otherwise be counted as "currently deferring" forever.
		const int64_t staleBefore = OTSYS_TIME() - Z_DEFER_STALE_MS;
		std::erase_if(s_zPlanDeferStreak, [staleBefore](const auto& kv) {
			return kv.second.lastMs < staleBefore;
		});
		// Worst streak is reported over the LIVE set, so it decays instead of pinning forever on
		// a bot that hibernated hours ago.
		uint32_t liveWorst = 0, liveWorstGuid = 0;
		for (const auto& [g, st] : s_zPlanDeferStreak) {
			if (st.count > liveWorst) {
				liveWorst = st.count;
				liveWorstGuid = g;
			}
		}
		botlog::debug("[ZPLAN_DEFER] {} deferred (budget {}ms), worst streak {} guid={} (peak {}), "
			"{} deferring now",
			s_zPlanDeferrals, Z_PLAN_TICK_BUDGET_MS, liveWorst, liveWorstGuid,
			s_zPlanDeferWorstStreak, s_zPlanDeferStreak.size());
	}

	if (jitter_tickBody > 150) {
		botlog::slow(jitter_tickBody, "[TICK_SLOW] body={}ms gap={}ms vt={}ms fne={}ms awake={} hib={} ewma={:.1f}ms",
			jitter_tickBody, jitter_tickGap, jitter_virtualTickMs, jitter_fneMs,
			jitter_awakeCount, jitter_hibCount, s_loadEwmaMs);
		// #101: name the costliest processBot of this tick (values the timer already took).
		if (botCostTickWorstGuid_ != 0) {
			auto wIt = guidToIndex_.find(botCostTickWorstGuid_);
			const BotState* wb = wIt != guidToIndex_.end() ? &bots_[wIt->second] : nullptr;
			const BotDiag* wd = wb ? botDiag(*wb) : nullptr;
			// #395: the same reason fields as the window lines, with the buckets of THAT call (us).
			botCostRoll_.slowTicks++;
			botlog::slow(jitter_tickBody, "[BOTCOST] slow_tick body={}ms botloop={}ms worst='{}' guid={} us={} ema={:.0f}us {}",
				jitter_tickBody, perf_botLoopUs / 1000, wb ? wb->name : std::string("?"), botCostTickWorstGuid_,
				botCostTickWorstUs_, wd ? wd->emaUs : 0.0f,
				wb ? botCostWhy(*wb, botCostTickWorstAcc_, true) : std::string("state=?"));
		}
	}
	// #101: per-bot cost window (top N, outliers, opt-in relocate / rotate out). Once a minute.
	if (jitter_tickEnd - botCostWinStartMs_ >= BOTCOST_WINDOW_MS) {
		botCostWindow(jitter_tickEnd);
	}
	// Threshold 200ms → 500ms (2026-05-26 PERF_INVESTIGATION findings):
	// Empirical observation at bots=0 + Legolas active combat + bots=2 23-hour
	// soak: the LXC scheduler floor produces 200-400ms blips that DO NOT
	// correlate with user-perceived lag (zero lagmarks correspond to them).
	// 500ms catches "real" stalls — anything user would notice as a hitch —
	// while filtering the constant LXC noise. Prior data at 200ms gave 92/hr
	// at bots=500 cast-watching active hunter, of which only ~5-10/hr were
	// actually user-visible (the ≥1s events). 500ms threshold is the new
	// signal-to-noise floor.
	if (jitter_tickGap > 500) {
		botlog::slow(jitter_tickGap, "[GAP_SLOW] gap={}ms body={}ms vt={}ms fne={}ms awake={} hib={} ewma={:.1f}ms",
			jitter_tickGap, jitter_tickBody, jitter_virtualTickMs, jitter_fneMs,
			jitter_awakeCount, jitter_hibCount, s_loadEwmaMs);
	}
}

// ============================================================================
// Per-bot processing
// ============================================================================

void BotEngine::processBot(BotState& bot) {
	// JITTER DIAGNOSTIC: per-bot timing. Threshold 10ms. RAII covers early returns below.
	// #101: the same two clock reads (now in us) also feed the per-bot cost EMA; no new read.
	// The name is looked up only on the slow path (it used to be copied on every call).
	// #395: while the call runs, s_botCostAcc points at the engine's per-call scratch, so the
	// BotCostScopes inside it say where the time went; what no scope claimed is BCB_OTHER. Merged
	// into the bot's window on exit. No allocation; the root itself adds no clock read (each scope
	// inside pays its own two). `/cavebot botcost buckets off` leaves s_botCostAcc null (A/B).
	struct ProcTimer {
		BotEngine& eng;
		BotDiag* diag;
		uint32_t guid;
		uint8_t stateKey;
		uint64_t startUs;
		ProcTimer(BotEngine& e, BotDiag* d, const BotState& b) :
			eng(e), diag(d), guid(b.guid), stateKey(BotEngine::botCostStateKey(b)) {
			if (diag && s_botCostBucketsOn) {
				eng.botCostCall_ = BotCostAcc {};
				s_botCostAcc = &eng.botCostCall_;
				s_botCostChildUs = 0;
			}
			startUs = botMonoUs();
		}
		ProcTimer(const ProcTimer&) = delete;
		ProcTimer& operator=(const ProcTimer&) = delete;
		~ProcTimer() {
			const uint64_t us = botMonoUs() - startUs;
			const BotCostAcc* call = nullptr;
			if (s_botCostAcc) {
				BotCostAcc& c = *s_botCostAcc;
				const uint64_t other = us > s_botCostChildUs ? us - s_botCostChildUs : 0;
				c.us[BCB_OTHER] += static_cast<uint32_t>(std::min<uint64_t>(other, UINT32_MAX));
				c.n[BCB_OTHER]++;
				s_botCostAcc = nullptr;
				s_botCostChildUs = 0;
				call = &c;
			}
			eng.botCostStateUs_[stateKey] += us;
			if (diag) eng.noteBotCost(*diag, guid, us, call);
			if (us > 10000) [[unlikely]] {
				auto it = eng.guidToIndex_.find(guid);
				// The bucket that took most of it: where to look first.
				size_t top = BCB_OTHER;
				if (call) {
					for (size_t i = 0; i < BCB_COUNT; i++) {
						if (call->us[i] > call->us[top]) top = i;
					}
				}
				botlog::slow(static_cast<int64_t>(us / 1000), "[PROCBOT_SLOW] guid={} name={} duration={}ms state={} top={}:{:.1f}ms",
					guid, it != eng.guidToIndex_.end() ? eng.bots_[it->second].name : std::string("?"), us / 1000,
					botCostStateKeyName(stateKey), call ? kBotCostBucketNames[top] : "off", call ? call->us[top] / 1000.0 : 0.0);
			}
		}
	};
	ProcTimer jitter_p(*this, botDiag(bot), bot);
	if (bot.resident) {
		tickResident(bot);
		return;
	}

	// MANUAL CONTROL MODE — only command-driven actions are processed.
	// No autonomous decisions (no random hunts, PK, vigilante, chat, etc.)
	auto player = bot.getPlayer();
	if (!player) {
		// DIAG (2026-05-22 Leander/Keira loop investigation): rate-limited per-guid log
		// to identify why playerRef.lock() returns null between activation and the next
		// tick. Cross-check against g_game().getPlayerByName(bot.name) — if it finds a
		// valid Player, our weak_ptr is stale (someone replaced the shared_ptr without
		// updating bot.playerRef). If g_game lookup also fails, the Player object got
		// destroyed and BotScheduler keeps trying to revive it.
		static std::unordered_map<uint32_t, int64_t> s_lastDeactLog;
		int64_t now = OTSYS_TIME();
		auto &lastLog = s_lastDeactLog[bot.guid];
		if (now - lastLog > 10000) {  // once per 10s per bot, max
			lastLog = now;
			auto gamePlayer = g_game().getPlayerByName(bot.name);
			botlog::debug("[DEACT_DIAG] {} (guid={}): player=null path. g_game lookup={} hibernated={} state={} pos=({},{},{}) town={}",
				bot.name, bot.guid,
				gamePlayer ? (gamePlayer->isRemoved() ? "found_removed" : "found_alive") : "not_found",
				bot.hibernated, static_cast<int>(bot.state),
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
				bot.townId);
		}
		bot.active = false;
		bot.state = BotAIState::INACTIVE;
		return;
	}
	if (player->isRemoved()) {
		// DIAG: same rate-limit, isRemoved path
		static std::unordered_map<uint32_t, int64_t> s_lastDeactLog2;
		int64_t now = OTSYS_TIME();
		auto &lastLog = s_lastDeactLog2[bot.guid];
		if (now - lastLog > 10000) {
			lastLog = now;
			botlog::debug("[DEACT_DIAG] {} (guid={}): isRemoved path. pos=({},{},{}) town={} state={} hibernated={}",
				bot.name, bot.guid,
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
				bot.townId, static_cast<int>(bot.state), bot.hibernated);
		}
		bot.active = false;
		bot.state = BotAIState::INACTIVE;
		return;
	}

	// Sync position
	bot.lastPos = bot.currentPos;
	bot.currentPos = player->getPosition();
	if (bot.lastPos != bot.currentPos) {
		noteWalkthroughStep(bot, player); //
	}
	// Lying in a bed (nap or bed logout) until tickRealismTimers takes the body off the map:
	// no AI at all. startBedSleep left the bot IDLE with no walk target and endHouseVisit queued the
	// house-exit planner, so doIdle would walk it off the bed in front of whoever watches.
	if (!bedSleepers_.empty() && bedSleepers_.count(bot.guid) > 0) {
		return;
	}
	syncBotLevel(bot, *player, "tick"); // #346: a level changed while awake re-gates at once
	dangerNoteHealth(bot, player);   // #96 near-death while working a spawn

	// Detect teleportation — clear stale walk state and navigation
	if (bot.lastPos.x != 0) {
		int32_t posDiff = std::max(
			std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(bot.lastPos.x)),
			std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(bot.lastPos.y)));
		int32_t tickDx = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(bot.lastPos.x));
		int32_t tickDy = std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(bot.lastPos.y));
		int32_t tickDz = std::abs(static_cast<int32_t>(bot.currentPos.z) - static_cast<int32_t>(bot.lastPos.z));
		// Normal FC: dx<=2, dy<=2, dz=1-2. Teleport: dx>2 OR dy>2 OR dz>2
		bool zJump = (tickDz > 0 && bot.fcState == FloorChangeState::NONE && (tickDx > 2 || tickDy > 2 || tickDz > 2));

		// Check if this is an EXPECTED teleport from a city route action (wagon, shrine, carpet, teleport tile)
		// Don't clear route state for these — the route waypoints account for the position jump
		if (posDiff > 10 || zJump) {
			// Check if this is an EXPECTED teleport from a route action or travel phase
			bool expectedRouteTP = false;

			// City route USE_WITH waypoints (wagons, shrines, carpets)
			if (bot.followingCityRoute && !bot.cityRouteWps.empty()) {
				size_t startCheck = bot.cityRouteIdx > 0 ? bot.cityRouteIdx - 1 : 0;
				size_t endCheck = std::min(bot.cityRouteIdx + 2, bot.cityRouteWps.size());
				for (size_t i = startCheck; i < endCheck; i++) {
					auto& wp = bot.cityRouteWps[i];
					if (wp.type == WaypointType::USE_WITH) {
						// `continue`, NOT `break`. Marking the jump expected keeps the route
						// (7a30eef3e's purpose) but on its own leaves cityRouteIdx pointing at
						// the PRE-teleport waypoint. Measured on the Feyrist->Thais trip: bot
						// used the exit shrine at route 19675 wp10, jumped 567 tiles to the
						// earth hub, and the cursor stayed on wp11 (33539,32209,7) — still in
						// Feyrist. followWaypoints' 200-tile sanity check then aborted the whole
						// route one tick later and stranded the bot at the hub, one step from
						// the wp12 flame it was supposed to walk onto.
						// Breaking here skipped the landing-match below, which is exactly the
						// auto-advance ab6155a38 describes for the hunt-phase mirror. Keep
						// scanning so it can run.
						expectedRouteTP = true;
						continue;
					}
					if (i >= bot.cityRouteIdx && isAtPosition(bot.currentPos, wp.pos, 3)) {
						expectedRouteTP = true;
						bot.cityRouteIdx = i;
						break;
					}
				}
			}
			// Travel phases that involve boat teleports
			if (bot.state == BotAIState::TRAVELING &&
				(bot.travelPhase == "teleported" || bot.travelPhase == "walk_from_boat")) {
				expectedRouteTP = true;
			}
			// Hunt-phase waypoints (PATROL/LEAVING/TRAVEL_TO) — same pattern as city route.
			// Recognizes USE_WITH (ladder/carpet/shrine) and "bot landed at upcoming wp"
			// (e.g. slime tile, server MoveEvent destination matching a known waypoint)
			// as expected teleports; auto-advances huntWaypointIdx when applicable.
			if (!expectedRouteTP && bot.state == BotAIState::HUNTING && bot.huntScriptId > 0) {
				const HuntScript* huntScript = nullptr;
				for (const auto& s : huntScripts_) {
					if (s.id == bot.huntScriptId) { huntScript = &s; break; }
				}
				if (huntScript) {
					const std::vector<Waypoint>* huntWps = nullptr;
					if (bot.huntPhase == HuntPhase::PATROLLING) {
						huntWps = &huntScript->patrolWaypoints;
					} else if (bot.huntPhase == HuntPhase::LEAVING) {
						huntWps = (bot.isRecoveryRoute && !bot.recoveryWaypoints.empty())
							? &bot.recoveryWaypoints : &huntScript->travelFromWaypoints;
					} else if (bot.huntPhase == HuntPhase::TRAVEL_TO) {
						huntWps = &huntScript->travelToWaypoints;
					}
					if (huntWps && !huntWps->empty()) {
						size_t startCheck = bot.huntWaypointIdx > 0 ? bot.huntWaypointIdx - 1 : 0;
						size_t endCheck = std::min(bot.huntWaypointIdx + 2, huntWps->size());
						for (size_t i = startCheck; i < endCheck; i++) {
							auto& wp = (*huntWps)[i];
							if (wp.type == WaypointType::USE_WITH) {
								// Same `break` -> `continue` correction as the city-route scan above,
								// for the same reason: ab6155a38 documents this block as "mark as
								// expected, preserve state, auto-advance huntWaypointIdx if
								// applicable", but breaking here skips that advance whenever the
								// USE_WITH is what caused the jump -- the normal case. Now live for
								// Feyrist hunt scripts 15/16/17/18, whose travel_from uses a USE_WITH
								// on the Feyrist exit shrine immediately before the hub flame.
								expectedRouteTP = true;
								continue;
							}
							if (i >= bot.huntWaypointIdx && isAtPosition(bot.currentPos, wp.pos, 3)) {
								expectedRouteTP = true;
								bot.huntWaypointIdx = i;
								break;
							}
						}
					}
				}
			}

			// Out of the map teleport that the floor-change code just stepped onto. That code judges the hop
			// later on this tick, and the route that needed it goes on from here.
			if (!expectedRouteTP && bot.fcState != FloorChangeState::NONE) {
				const auto planned = s_plannedFc.find(bot.guid);
				expectedRouteTP = planned != s_plannedFc.end() && planned->second.portal.kind == botnav::ZPortalKind::TELEPORT
					&& bot.currentPos.z == planned->second.portal.landing.z && isAtPosition(bot.currentPos, planned->second.portal.landing, 1);
			}

			// BOT_TELEPORT_TILE_SAFETY Phase 2a + shrine bridge. This is the one place per bot
			// per tick where a real position jump is already detected and classified, so both
			// repairs ride it for free:
			//
			//  (1) townId resync. A teleport-tile relocation (mystic flame, forcefield, Lua
			//      MoveEvent, boat, wagon) moves the bot across the world without touching
			//      bot.townId, leaving city routes pointed at the old town — e.g. a bot back
			//      from Feyrist keeps townId=26 whose depot/temple are inside Feyrist.
			//      syncTownIdToPos self-guards: it no-ops on detected==0 (which is how the
			//      Adventurer's-Stone island carve-out works) and on detected==bot.townId.
			//  (2) shrine storage. If the jump landed the bot at an elemental shrine hub, stamp
			//      Storage.ShrineEntrance now so the hub's flames work when it steps on one.
			//
			// Both run on the EXPECTED and UNEXPECTED branches: `expectedRouteTP` covers city
			// route USE_WITH (wagons/carpets/shrines) and boat travel, which are precisely the
			// canonical cross-town moves, so it needs the resync at least as much.
			syncTownIdToPos(bot);
			if (botNearShrineHub(bot.currentPos)) {
				botStampShrineReturn(player, "teleport-jump");
			}

			// BOT_TELEPORT_TILE_SAFETY diagnostic. The expected/unexpected decision below
			// decides whether the bot KEEPS its city route or has it wiped, and it is the
			// prime suspect for "bots walk the Feyrist route correctly, arrive at the earth
			// hub, and lose it". Both outcomes are castLog-only, which never reaches
			// journalctl, so mirror the decision here. Gated on actually having a route, so
			// this fires only on the rare jump-while-routed case, not on every teleport.
			if (bot.followingCityRoute && !bot.cityRouteWps.empty()) {
				botlog::debug("[ROUTETP] {} jump={} tiles ({},{},{})->({},{},{}) expected={} "
					"routeIdx={}/{} dest='{}' -> route will be {}",
					player->getName(), posDiff,
					bot.lastPos.x, bot.lastPos.y, bot.lastPos.z,
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
					expectedRouteTP ? 1 : 0, bot.cityRouteIdx, bot.cityRouteWps.size(),
					bot.lastRouteDestination, expectedRouteTP ? "KEPT" : "*** WIPED ***");
			}

			if (expectedRouteTP) {
				// Expected route teleport — just clear walk queue, keep route intact
				if (!player->listWalkDir.empty()) {
					player->listWalkDir.clear();
					player->stopEventWalk();
				}
				castLog(bot, fmt::format("ROUTE_TP: Expected {} tile jump (z: {}→{}) from route action",
					posDiff, bot.lastPos.z, bot.currentPos.z));
			} else {
				if (!player->listWalkDir.empty()) {
					player->listWalkDir.clear();
					player->stopEventWalk();
				}
				if (bot.fcState != FloorChangeState::NONE) {
					resetFloorChange(bot);
				} else {
					zForgetBotPlanHistory(bot.guid, "teleport"); // #213: a jump breaks any ping-pong
				}
				if (bot.followingCityRoute) {
					bot.followingCityRoute = false;
					bot.cityRouteWps.clear();
					bot.cityRouteIdx = 0;
				}
				bot.hasFleeTarget = false;
				bot.fleeDirectional = false;
				castLog(bot, fmt::format("TELEPORT: Detected {} tile jump (z: {}→{}), cleared walk state",
					posDiff, bot.lastPos.z, bot.currentPos.z));

				// Auto-advance past teleport waypoints during PATROLLING/LEAVING/TRAVEL_TO.
				// Catches "bot was at/near current wp, then server-teleported to a destination
				// unrelated to any known wp" — e.g. Nightmare Isles dimensional portal which
				// teleports to one of 3 random mainland coords. The EXPECTED check above
				// handles cases where the destination matches an upcoming wp; this handles
				// cases where it doesn't.
				//
				// Tolerance 3 (matches EXPECTED check): bot.lastPos lags by one engine tick.
				// If the bot walked from wps[idx-1] toward wps[idx] and stepped on a Lua
				// MoveEvent tile mid-walk, lastPos is the prior tick's position (typically
				// wps[idx-1] or in transit), NOT the just-stepped-on wps[idx]. Chebyshev=3
				// covers both "still walking from prev wp" and "just arrived at current wp".
				//
				// deathPauseUntil guard: on the first tick after death respawn, posDiff is
				// huge (death tile → temple) and triggers teleport-detection. The wps are
				// preserved (per comment at line 4795) so auto-advance could falsely fire
				// if bot died near a waypoint. Skip the advance during the offline/chill
				// window — line 6153 zeroes deathPauseUntil once chill expires.
				if (bot.state == BotAIState::HUNTING && bot.huntScriptId > 0 &&
					bot.deathPauseUntil <= OTSYS_TIME()) {
					const HuntScript* script = nullptr;
					for (const auto& s : huntScripts_) {
						if (s.id == bot.huntScriptId) { script = &s; break; }
					}
					if (script) {
						const std::vector<Waypoint>* wps = nullptr;
						const char* phaseName = "HUNT";
						if (bot.huntPhase == HuntPhase::PATROLLING) {
							wps = &script->patrolWaypoints;
							phaseName = "PATROL";
						} else if (bot.huntPhase == HuntPhase::LEAVING) {
							wps = (bot.isRecoveryRoute && !bot.recoveryWaypoints.empty())
								? &bot.recoveryWaypoints : &script->travelFromWaypoints;
							phaseName = "LEAVING";
						} else if (bot.huntPhase == HuntPhase::TRAVEL_TO) {
							wps = &script->travelToWaypoints;
							phaseName = "TRAVEL_TO";
						}
						if (wps && bot.huntWaypointIdx < wps->size()) {
							auto& wp = (*wps)[bot.huntWaypointIdx].pos;
							if (isAtPosition(bot.lastPos, wp, 3) && bot.lastPos.z == wp.z) {
								bot.huntWaypointIdx++;
								bot.huntWaypointSkipCount = 0;
								castLog(bot, fmt::format("{}: Teleported from wp {}/{} — auto-advanced",
									phaseName, bot.huntWaypointIdx, wps->size()));
							}
						}
					}
				}
			}
		}
	}

	// Periodic heartbeat — 60s status summary to Cast Chat
	{
		auto now = OTSYS_TIME();
		auto& lastHB = s_lastHeartbeat[bot.guid];
		if (now - lastHB >= HEARTBEAT_INTERVAL_MS) {
			lastHB = now;
			logHeartbeat(bot);
		}
	}

	// Death pause — two-phase re-login system
	// Phase 1: offline (1s) — guid is in dyingBots_ (strong ref keeps Player alive)
	// Phase 2: temple chill (10-60s) — bot is online, activated, casting, but AI idle
	if (bot.deathPauseUntil > 0) {
		if (OTSYS_TIME() < bot.deathPauseUntil) {
			return; // Still paused, skip all AI
		}

		auto dyingIt = dyingBots_.find(bot.guid);
		if (dyingIt != dyingBots_.end()) {
			// === Phase 1 expired: re-login bot at temple ===
			auto dyingPlayer = dyingIt->second;
			if (dyingPlayer) {
				// loginPosition already set to temple by Player::death() (line 3798)
				dyingPlayer->health = dyingPlayer->healthMax;
				dyingPlayer->mana = dyingPlayer->getMaxMana();
				dyingPlayer->spawn(); // Re-place on map, re-add to game maps
				g_game().addCreatureHealth(dyingPlayer);
				g_game().addPlayerMana(dyingPlayer);
			}
			dyingBots_.erase(dyingIt);

			// #384: settle the hunt it died in NOW, on the temple, not after the chill. The chill ends
			// in preDeathState, so that is what gets resolved: a dead patrol becomes RESUPPLYING (or a
			// death-loop abort) here, instead of PATROLLING again 10-60 s later at the temple.
			// #386: a death in PK_ATTACK with a hunt goes through the same hunt decision (RESUPPLYING /
			// PREPARING / death-loop abort) instead of IDLE with the hunt and its spawn reservation left behind.
			if (bot.preDeathState == BotAIState::PK_ATTACK) {
				bot.state = bot.huntScriptId > 0 ? BotAIState::HUNTING : BotAIState::IDLE;
				botlog::debug("[DEATH_RESUME] bot='{}' guid={} died_in=PK_ATTACK hunt={} -> {}", bot.name, bot.guid,
					bot.huntScriptId, bot.huntScriptId > 0 ? "hunt decision" : "IDLE");
			} else {
				bot.state = bot.preDeathState;
			}
			resumeHuntAfterDeath(bot);
			bot.preDeathState = bot.state;

			// Phase 2: chill at temple 10-60s (bot is online, casting, but idle)
			int32_t chillSecs = uniform_random(10, 60);
			bot.deathPauseUntil = OTSYS_TIME() + chillSecs * 1000LL;
			bot.state = BotAIState::IDLE;
			castLog(bot, fmt::format("DEATH: Re-logged at temple, chilling for {}s", chillSecs));
			return;
		}

		// === Phase 2 expired: resume normal activity ===
		bot.deathPauseUntil = 0;

		// Party hunt support bot re-join: if partyHuntId still valid, teleport to EK and resume
		if (bot.partyHuntId > 0 && !bot.isPartyHuntLeader) {
			auto phIt = s_partyHuntMembers.find(bot.partyHuntId);
			if (phIt != s_partyHuntMembers.end()) {
				// Party still active — teleport to EK and resume PARTY state
				auto leaderIt = s_partyHuntLeaderGuid.find(bot.partyHuntId);
				if (leaderIt != s_partyHuntLeaderGuid.end()) {
					auto leaderIdx = guidToIndex_.find(leaderIt->second);
					if (leaderIdx != guidToIndex_.end()) {
						auto& leaderBot = bots_[leaderIdx->second];
						auto player = bot.getPlayer();
						auto leaderPlayer = leaderBot.getPlayer();
						if (player && leaderPlayer) {
							// Same FC-safety as the formation path: never drop a re-joining
							// support onto the leader's exact tile unvetted.
							std::unordered_set<uint64_t> rejoinReserved;
							const Position rejoinPos = choosePartyPlacement(bot,
								leaderPlayer->getPosition(), rejoinReserved, "rejoin", false);
							s_ptrail.respawnTele++; // [PTRAIL]: ACCEPTED teleport (death-respawn rejoin)
							// TRAIL: rejoin is instant by design (temple can be cross-town) — make
							// sure no pre-death cursor survives into the fresh episode.
							s_followerCursor.erase(bot.guid);
							s_followerZHopSession.erase(bot.guid);
							// BOT_PARTY_INVITE_RENDEZVOUS trap #5: if this member is still enrolled
							// in an assembly, walk back from the temple instead of teleporting onto
							// the leader — that teleport is the exact pop-in the feature removes.
							if (auto rvIt = s_rvMember.find(bot.guid); rvIt != s_rvMember.end()) {
								if (auto aIt = s_partyAssembly.find(rvIt->second); aIt != s_partyAssembly.end()) {
									for (auto& m : aIt->second.members) {
										if (m.guid != bot.guid) continue;
										// Same approach decision as enrolment: from the temple this will
										// normally stage off-screen near the leader and walk in,
										// rather than boat all the way back.
										beginAssemblyApproach(bot, aIt->second, m);
										break;
									}
									bot.state = BotAIState::IDLE; // the supervisor drives it again
									bot.activatedAt = 0;
									castLog(bot, "DEATH: re-entering party assembly from temple (no teleport)");
									return;
								}
							}
							if (rejoinPos.x != 0) { // #277: else PARTY from the temple; the follow net teleports it
								BOT_RESCUE_TELEPORT(bot, player, rejoinPos, true);
								bot.currentPos = rejoinPos;
							}
							bot.state = BotAIState::PARTY;
							castLog(bot, fmt::format("DEATH: Party hunt still active, re-joining EK at ({},{},{})",
								bot.currentPos.x, bot.currentPos.y, bot.currentPos.z));
							return;
						}
					}
				}
				// Failed to find leader — clear party state and go idle
				bot.partyHuntId = 0;
				bot.partyRole = 0;
				bot.partyLeaderGuid = 0;
			} else {
				// Party dissolved while we were dead — clear state
				bot.partyHuntId = 0;
				bot.partyRole = 0;
				bot.partyLeaderGuid = 0;
				s_botToPartyHunt.erase(bot.guid);
			}
		}

		if (bot.preDeathState == BotAIState::PK_ATTACK) {
			bot.state = BotAIState::IDLE; // Don't resume PK after death
		} else {
			bot.state = bot.preDeathState; // Resume hunt/travel/idle
		}
		castLog(bot, fmt::format("DEATH: Temple chill over, resuming state={}",
			botStateName(bot.state)));
		// Travel state is intact, but the journey goes on from the respawn temple: #427 re-checks it there
		// (arrived when that is the destination, re-planned when it is not the source town). A hunt was
		// already settled at the re-login (#384, resumeHuntAfterDeath: RESUPPLYING / PREPARING, or the #99
		// death-loop abort).
		resumeJourneyAfterDeath(bot);
		s_deathLoopAbortPending.erase(bot.guid); // consumed there; never carried past a chill
	}

	// Detect z-change for attack grace period
	if (bot.currentPos.z != bot.lastPos.z && bot.lastPos.z != 0) {
		s_lastZChangeTime[bot.guid] = OTSYS_TIME();
		s_zChangeLatch[bot.guid] = ZChangeLatch { bot.lastPos, bot.currentPos, OTSYS_TIME() }; // #386 GRACE-FC

		// Clear stale walk queue on unexpected z-change during waypoint following.
		// The remaining steps in listWalkDir are for the OLD floor — executing them
		// can cause further accidental z-changes (cascading ramp transitions).
		bool isFollowingWps = bot.followingCityRoute ||
			bot.state == BotAIState::TRAVELING ||
			(bot.state == BotAIState::HUNTING && bot.huntScriptId > 0);
		if (isFollowingWps && bot.fcState == FloorChangeState::NONE) {
			auto zPlayer = bot.getPlayer();
			if (zPlayer && !zPlayer->listWalkDir.empty()) {
				zPlayer->listWalkDir.clear();
				zPlayer->stopEventWalk();
			}
		}
	}

	// Stuck detection: attack adjacent blockers after 3s of no movement during active navigation
	static constexpr int64_t STUCK_ATTACK_INTERVAL_MS = 3000;
	if (bot.currentPos != bot.lastPos) {
		s_lastMoveTime[bot.guid] = OTSYS_TIME();
		botMoveNoteStep(bot); // #198: the U-turn test needs the last step's direction
		oscillationNoteMove(bot, player); // #100: period-2/3 bounce (tile changes only)
	} else if (bot.active && (bot.state == BotAIState::HUNTING || bot.state == BotAIState::TRAVELING)) {
		auto moveIt = s_lastMoveTime.find(bot.guid);
		int64_t lastMove = (moveIt != s_lastMoveTime.end()) ? moveIt->second : OTSYS_TIME();
		if (OTSYS_TIME() - lastMove > STUCK_ATTACK_INTERVAL_MS) {
			tryAttackBlockingMonster(bot);
			s_lastMoveTime[bot.guid] = OTSYS_TIME();
		}
	}

	// Auto-detect town from position. Movement-gated for the common case; periodic
	// safety-net every ~10s (100 ticks @ 100ms) catches the chicken-and-egg deadlock
	// where a bot stuck due to a stale townId would never move → never re-detect.
	// Cost at 200 bots: ~600 ops/sec. Do NOT call player->setTown() — preserve DB town for death respawn.
	// #389: pickBotTown (hunt town on a hunt, else reachability-aware), the same rule as syncTownIdToPos.
	if (bot.currentPos != bot.lastPos || bot.townId == 0 || (bot.tickCounter % 100) == 0) {
		uint32_t detectedTown = pickBotTown(bot, "step");
		if (detectedTown > 0 && detectedTown != bot.townId) {
			auto town = g_game().map.towns.getTown(detectedTown);
			if (town) {
				bot.townId = detectedTown;
				noteTownSwitch();
				auto nameIt = travelTownNames_.find(detectedTown);
				bot.townName = nameIt != travelTownNames_.end() ? nameIt->second : town->getName();
			}
		}
	}

	// #144: a failed step (creature on the next tile) pops its direction anyway and the rest of the
	// queue runs one tile off the planned line. Drop it here so this tick's handler re-plans from
	// the tile the bot is really on. After the teleport / z-change handling above (they clear the
	// queue themselves) and before the FC machine and the state handler.
	checkWalkDesync(bot, player);

	// Never in a house a bot does not own, never where no walk out of a house starts (5 s cadence).
	houseExitGuard(bot, "tick", false);

	// #368 item 3 / #377 item 6: drag a movable solid item off the next walk tile before the step, as a
	// player would (pushMovableBlocker, bot_liveness.cpp; [MOVE_BLOCKER]). The planner paths through such
	// items (FLAG_IGNOREBLOCKITEM) but the step refuses them. This used to be Monster::pushItems on BLOCKPATH
	// tiles only: a solid-only item (a movable statue) never qualified, and an item it could not push was
	// deleted from the map. A BLOCKPATH-only item does not refuse a step, so it is left alone now.
	if (!player->listWalkDir.empty()) {
		const Direction nextDir = player->listWalkDir.back();
		const Position nextPos = getNextPosition(nextDir, player->getPosition());
		auto nextTile = g_game().map.getTile(nextPos);
		if (nextTile && nextTile->hasFlag(TILESTATE_BLOCKSOLID)) {
			pushMovableBlocker(bot, player, nextTile, nextDir);
		}
	}

	// #31: a pushable monster (Cake Golem, ...) that stepped onto the next walk tile is dragged aside,
	// as a player would (pushBlockingCreature, bot_liveness.cpp; [CREATURE_PUSH]). Not in a fight (the
	// bot's target, or a PK), and never the golem the bot is luring.
	resolveCreaturePush(bot);
	if (!player->listWalkDir.empty() && bot.state != BotAIState::COMBAT && bot.state != BotAIState::PK_ATTACK) {
		const Position nextPos = getNextPosition(player->listWalkDir.back(), player->getPosition());
		const auto nextTile = g_game().map.getTile(nextPos);
		if (nextTile && nextTile->getCreatureCount() == 1 && !nextTile->hasFlag(TILESTATE_BLOCKSOLID)) {
			const auto top = nextTile->getTopCreature();
			if (top && top->getMonster() && top != player->getAttackedCreature()) {
				std::vector<Position> ahead;
				Position p = nextPos;
				const auto &q = player->listWalkDir;
				for (size_t i = 1; i <= 3 && i < q.size(); ++i) {
					p = getNextPosition(q[q.size() - 1 - i], p);
					ahead.push_back(p);
				}
				pushBlockingCreature(bot, player, nextPos, ahead, eventLureGolemOf(bot.guid), "walk");
			}
		}
	}

	// Handle floor change state machine (needed for z-transitions during navigation)
	if (bot.fcState != FloorChangeState::NONE) {
		handleFloorChange(bot);
		return;
	}

	// A boss raid owns its members from the Gnomebase on (before self-defense: nobody leaves the group for a fight).
	if (tickRaid(bot, player)) {
		return;
	}

	// Adventurer's Stone trip — fully takes over the AI tick. Placed AFTER handleFloorChange
	// so stairs_up/stairs_down mid-trip still work, but BEFORE doSelfDefense and state
	// dispatch — bot doesn't fight back during a trip; if killed, pauseBotForDeath cleanup
	// aborts the trip cleanly. The trip is short and entirely in safe (non-PvP) territory
	// for most populations, so this trade-off is acceptable.
	if (bot.advStoneActive) {
		doAdventurerStone(bot);
		return;
	}

	// Self-defense: detect player attackers before state dispatch
	// PK_ATTACK bots also need self-defense (vigilante attacks them → fight/flee/ignore)
	// PARTY bots skip self-defense — they follow the leader, not fight PKers independently
	if (bot.state != BotAIState::INACTIVE && bot.state != BotAIState::PARTY) {
		doSelfDefense(bot);
	}

	// #171: doSelfDefense answers PLAYER attackers only. An IDLE/DWELLING/TRAVELING bot attacked by a monster
	// (woken inside a spawn, or a dwell spot next to one) fights back here instead of healing
	// forever. Owns the tick while engaged; never writes bot.state; tears itself down on any state
	// change (it is called for every state so a stale engagement is always cleared).
	if (tickIdleDefense(bot)) {
		return;
	}

	// BOT_SUPPLY_REALISM: a fishing run only ticks from doDwelling, so any transition OUT of
	// IDLE/DWELLING abandons it. Catching that here — one guarded call covering combat, PK,
	// flee, hunt, travel and party in a single place — is what stops a stretched dwellUntil
	// outliving the run (virtualAdvanceDwelling is a pure timer, and bot_party.cpp's
	// recruitment snapshot copies dwellUntil verbatim).
	// IDLE stays exempt only while a walk is actually claimed — that covers both legitimate
	// legs of a trip (the outbound one runs in IDLE by design, and so does RETURNING). The
	// moment an admin command forces IDLE and clears hasWalkTarget (`stop`, `resume`, ...)
	// the exemption lapses and the run is torn down, instead of being orphaned with nothing
	// ticking it — doDwelling is the only thing that drives a session.
	if (isFishing(bot.guid) && bot.state != BotAIState::DWELLING
	    && !(bot.state == BotAIState::IDLE && bot.hasWalkTarget)) {
		castLog(bot, "FISH: interrupted — leaving the shore");
		clearFishingRun(bot.guid);
	}

	// BOT_SHRINE_IDLE: same guard, and the IDLE+hasWalkTarget exemption is MANDATORY here rather
	// than copied for symmetry. The run is created at selection time in APPROACH and the outbound
	// walk runs in IDLE by design, so without the exemption this fires on the very first tick
	// after the reroll and kills every visit before the bot takes a step. The exemption lapses the
	// moment an admin command forces IDLE and clears hasWalkTarget (`stop`, `resume`), which is
	// exactly when the run should be torn down instead of orphaned.
	if (isShrineVisiting(bot.guid) && bot.state != BotAIState::DWELLING
	    && !(bot.state == BotAIState::IDLE && bot.hasWalkTarget)) {
		castLog(bot, "SHRINE: interrupted — leaving the shrine");
		endShrineVisit(bot.guid, "interrupted");
	}
	// #480: the same guard for a HOUSE visit (the virtual twin, virtualTickVisitRuns, already ends a
	// run whose bot left DWELLING). Without it a run orphaned in APPROACH survived travel and fired its
	// settle deadline on an unrelated walk in another town, ten minutes later.
	if (isHouseVisiting(bot.guid) && bot.state != BotAIState::DWELLING
	    && !(bot.state == BotAIState::IDLE && bot.hasWalkTarget)) {
		castLog(bot, "HOUSE: interrupted — leaving the house visit");
		endHouseVisit(bot.guid, "interrupted");
	}

	// Re-assert the mount intent for a bot that rolled one but could not act on it yet —
	// almost always because it reconnected inside a town PZ, where toggleMount(true) refuses.
	// Deliberately here rather than in tickLivenessBehaviors: that function early-returns on
	// !listWalkDir.empty(), so a bot walking continuously out of town would never be checked,
	// which is exactly the moment we are waiting for. bot.tickCounter is guid-phased by
	// botInitialTickPhase, so the population spreads across the window instead of all firing
	// on the same tick; the cost per bot per tick is a handful of integer compares, and the
	// toggleMount call itself only runs for a bot that is both unmounted and wants a mount.
	static constexpr uint32_t MOUNT_RETRY_INTERVAL_TICKS = 300;  // ~30s at 100ms/tick
	if (bot.attackerId == 0 && bot.huntTargetId == 0
	    && bot.state != BotAIState::COMBAT && bot.state != BotAIState::FLEEING
	    && bot.state != BotAIState::PK_ATTACK
	    && (bot.tickCounter % MOUNT_RETRY_INTERVAL_TICKS) == 0) {
		tryOpportunisticMount(bot, player);
	}

	if (bot.state != BotAIState::PK_ATTACK && bot.state != BotAIState::COMBAT && bot.state != BotAIState::PARTY)
		botcompat::resetHand(player);

	// Dispatch by state
	// #120: give a walk that was issued off-screen its observed-tier pause roll on the first tick
	// it is watched. Before the state handler so a pause it starts is seen by this tick's logic.
	maybeObservedMidWalkPause(bot, player);

	if (!s_gangLeave.empty()) {
		tickGangLeave(bot); // #166 telemetry only
	}
	// #166: a bot stepping aside for another one finishes that step before its own task resumes.
	if (!s_yieldHoldUntil.empty() && tickYieldHold(bot, player)) {
		return;
	}
	// #80 guild assist: an answering ally walks to the fight, then (a woken one) waits out its PZ lock
	// and walks off-screen to log out. Owns the tick while approaching or leaving; COMBAT runs the fight.
	if (!assistAllies_.empty() && tickGuildAssistAlly(bot, player)) {
		return;
	}
	// Seasonal events (bot_event.cpp): a bot on an event run is driven by its strategy until LEAVE.
	// Returns false (falls through to the state switch) while a leg rides the normal TRAVELING /
	// HUNTING handlers or the bot is in COMBAT/FLEEING.
	// #54: a journey left behind in IDLE/DWELLING (travelDestTownId set) is resumed or cleared after
	// TRAVEL_STALL_MS. Before the event hook, whose TOWN leg waits on travelDestTownId.
	checkTravelStall(bot);
	// Called with no run too: a bot that wandered into the Fury Dungeon is put out there (crystal #88).
	if (tickEventRun(bot, player)) {
		return;
	}

	switch (bot.state) {
		case BotAIState::IDLE:
			doIdle(bot);
			break;
		case BotAIState::DWELLING:
			doDwelling(bot);
			break;
		case BotAIState::TRAVELING:
			doTraveling(bot);
			break;
		case BotAIState::HUNTING:
			doHunting(bot);
			break;
		case BotAIState::COMBAT:
			doCombat(bot);
			break;
		case BotAIState::FLEEING:
			doFleeing(bot);
			break;
		case BotAIState::PK_ATTACK:
			doPKAttack(bot);
			break;
		case BotAIState::PARTY: {
			BotCostScope costScope(BCB_PARTY); // #410 (path/target/combat inside keep their own buckets)
			doParty(bot);
			break;
		}
		default:
			break;
	}
}

void BotEngine::greetVisitedNpc(BotState& bot, const std::shared_ptr<Player>& player, const std::string& npcName) {
	// Canary's FOCUS_GREETWORDS is { "hi", "hello" } (data/npclib/npc_system/modules.lua) -- "hey"/"heya" are said
	// but draw no reply, which is what happens when a real player uses them too.
	static const char* kGreetings[] = { "hi", "hello", "hey", "heya" };
	const char* greet = kGreetings[uniform_random(0, 3)];
	botMoveFaceNpc(bot, player);
	botSayLocal(player, greet);
	castLog(bot, fmt::format("IDLE: greeting NPC '{}' with '{}'", npcName, greet));
	// Journal signal so NPC visits are verifiable without an in-game observer (castLog only reaches cast viewers /
	// verboseLog bots). Bounded by the dwell, so this cannot spam even with the whole pool awake.
	botlog::debug("[POI_SELECT_NPC] bot guid={} name='{}' town={} greeted '{}' with '{}' at ({},{},{})",
		bot.guid, bot.name, bot.townId, npcName, greet, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
}

// ============================================================================
// IDLE state
// ============================================================================

void BotEngine::doIdle(BotState& bot) {
	auto player = bot.getPlayer();
	if (!player) return;

	// Gang-PK staging (Feature 1): if this bot is a committed gang member, drive its walk to the
	// PZ-edge stage tile and the synchronized burst. Consumes the tick while staging.
	if (s_gangByGuid.count(bot.guid)) {
		if (handleGangStaging(bot)) return;
	}

	// #87: a sparring bot is owned by the spar until it ends (consumes the tick).
	if (!s_sparByGuid.empty() && handleSpar(bot)) return;

	// BOT_PARTY_INVITE_RENDEZVOUS: a member walking in to join a party. MUST come before the
	// activation fallback below, which would teleport it to its temple, and before every walk
	// this function can otherwise start. Consumes the tick, exactly like gang staging.
	if (!s_rvMember.empty() && s_rvMember.count(bot.guid) > 0) {
		if (handleAssemblyStaging(bot)) return;
	}

	// #480: an IDLE stretch with no reroll for IDLE_STUCK_MS is forced to reroll. Up here, ahead of
	// every silent early return below (walk queue, depot timers, return walk, ...).
	if (checkIdleStuck(bot)) return;

	// Idle litter drop (drop-only, once per wake). Self-gates: it resets its stop
	// clock whenever the bot is walking or on an errand, so calling it up front (before
	// doIdle's navigation/return/route early-returns) correctly tracks genuine stops.
	maybeFidgetDrop(bot);

	// 1-min post-activation fallback: if bot is stuck IDLE with no active task after activation,
	// teleport to its town temple. Guards: hasWalkTarget/followingCityRoute mean bot IS making progress.
	if (bot.activatedAt > 0 && s_debugPinned.count(bot.guid) > 0) {
		// A pinned bot standing still is doing exactly what the operator asked; never teleport it
		// away on its own (#124). doActivityReroll, which normally clears activatedAt, returns
		// before reaching that line for a pinned bot, so clear it here.
		bot.activatedAt = 0;
	}
	if (bot.activatedAt > 0 && OTSYS_TIME() - bot.activatedAt > 60000
	    && !bot.hasWalkTarget && !bot.followingCityRoute) {
		bot.activatedAt = 0;
		teleportToTemple(bot);
		castLog(bot, "ACTIVATION_FALLBACK: 60s idle — teleporting to temple");
		return;
	}

	bool pzLocked = isBotPzLocked(bot);

	// PK re-engage: if recently-fought target reappears within 7 tiles, resume fight
	// Window: 60s OR while bot still has PZ-lock (whichever is longer)
	auto reIt = s_reengageTarget.find(bot.guid);
	if (reIt != s_reengageTarget.end() && (s_debugPinned.count(bot.guid) > 0 || inHumanLedParty(bot))) {
		// #91 follow-up: a human-led party member never resumes an old fight either.
		// Debug-pinned: resuming an old fight is self-initiated PvP (#124). Drop the memory.
		s_reengageTarget.erase(reIt);
		s_reengageUntil.erase(bot.guid);
		reIt = s_reengageTarget.end();
	}
	if (reIt != s_reengageTarget.end()) {
		bool timerExpired = OTSYS_TIME() > s_reengageUntil[bot.guid];
		bool stillPzLocked = player->isPzLocked();
		if (timerExpired && !stillPzLocked) {
			s_reengageTarget.erase(bot.guid);
			s_reengageUntil.erase(bot.guid);
		} else {
			auto reTarget = g_game().getCreatureByID(reIt->second);
			// No-PvP worlds: never resume a fight against a real player (see checkRandomPK).
			const auto rePlayer = reTarget ? reTarget->getPlayer() : nullptr;
			const bool blockedByNoPvp = rePlayer && !rePlayer->isBotPlayer()
				&& botcompat::worldIsNoPvp();
			if (reTarget && !blockedByNoPvp && !reTarget->isRemoved() && reTarget->getHealth() > 0) {
				auto tpos = reTarget->getPosition();
				int32_t dx = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(tpos.x));
				int32_t dy = std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(tpos.y));
				int32_t dist = std::max(dx, dy);
				if (dist <= 7 && bot.currentPos.z == tpos.z) {
					castLog(bot, fmt::format("PK RE-ENGAGE: Target {} reappeared at dist={}",
						reTarget->getName(), dist));
					if (starterIslandPeace(bot, tpos, "re_engage") || !botcompat::preparePvp(player, reTarget, botpvp::Intent::Focus)) {
						s_reengageTarget.erase(bot.guid);
						s_reengageUntil.erase(bot.guid);
						return;
					}
					if (!botcompat::expertPvpOn()) player->setSecureMode(false);
					bot.state = BotAIState::PK_ATTACK;
					bot.pkTarget = reIt->second;
					bot.combatStartTime = OTSYS_TIME();
					bot.lastCombatProgress = OTSYS_TIME();
					bot.combatHpCheckTime = OTSYS_TIME();
					bot.combatHpBaseline = 0;
					bot.combatStalemateCount = 0;
					bot.hasWalkTarget = false;
					bot.pvpManaSpent = 0;
					s_reengageTarget.erase(bot.guid);
					s_reengageUntil.erase(bot.guid);
					return;
				}
			}
		}
	}

	// Post-combat return walk: walk back to pre-combat position
	auto returnIt = s_returnPos.find(bot.guid);
	if (returnIt != s_returnPos.end()) {
		auto timeIt = s_returnStartTime.find(bot.guid);
		int64_t returnStart = timeIt != s_returnStartTime.end() ? timeIt->second : 0;

		// 60s timeout — give up
		if (OTSYS_TIME() - returnStart > 60000) {
			castLog(bot, "RETURN: Timeout, giving up");
			s_returnPos.erase(bot.guid); s_returnStartTime.erase(bot.guid);
		}
		// Arrived (within 3 tiles, same z)
		else if (bot.currentPos.z == returnIt->second.z &&
				 isAtPosition(bot.currentPos, returnIt->second, 3)) {
			castLog(bot, "RETURN: Arrived at pre-combat position");
			s_returnPos.erase(bot.guid); s_returnStartTime.erase(bot.guid);
		}
		// Different z — floor change needed
		else if (bot.currentPos.z != returnIt->second.z && bot.fcState == FloorChangeState::NONE) {
			bool goDown = returnIt->second.z > bot.currentPos.z;
			castLog(bot, fmt::format("RETURN: Floor change {} to z={}", goDown ? "DOWN" : "UP", returnIt->second.z));
			startFloorChange(bot, goDown, returnIt->second);
			return;
		}
		// Same z — walk to position
		else if (bot.currentPos.z == returnIt->second.z) {
			if (!player->listWalkDir.empty()) return; // Walking in progress
			if (!goToWithDoors(bot, returnIt->second)) {
				const BotBlockProbe& rpr = probeBotBlocker(bot, returnIt->second, 3);
				noteBotBlocked(bot, "return", returnIt->second, rpr);
				if (resolveBotBlock(bot, rpr, "return") != BotYieldResult::NONE) {
					return; // #166: a bot in the way -- keep the return walk, it clears in a moment
				}
				castLog(bot, "RETURN: Can't pathfind, giving up");
				s_returnPos.erase(bot.guid); s_returnStartTime.erase(bot.guid);
			}
			return;
		}
		// FC in progress — wait
		else { return; }
	}

	// Vigilante: scan for PKers (IDLE state)
	checkVigilante(bot);
	if (bot.state != BotAIState::IDLE) return;

	// Random PK roll
	checkRandomPK(bot);
	if (bot.state != BotAIState::IDLE) return;

	// Gang-PK initiation (Feature 1): a bot standing in a PZ may recruit nearby idle bots to
	// jump an exposed victim just outside. Sets up a session; members are driven by the staging
	// handler at the top of doIdle next tick.
	checkGangJump(bot);
	if (bot.state != BotAIState::IDLE || s_gangByGuid.count(bot.guid)) return;

	// #87: two bots of a similar level near a depot may start a spar.
	checkSparStart(bot);
	if (isSparring(bot.guid)) return;

	// PZ-blocked roaming (Feature 2): while genuinely pz-locked, mill around non-PZ space instead
	// of routing into a depot/temple/boat PZ.
	if (handlePzRoam(bot)) return;

	// Follow active city route FIRST — takes priority over depot walk and everything else.
	// followCityRoute() has its own walk-queue management, so we must NOT block with listWalkDir.
	if (bot.followingCityRoute) {
		CityRouteEnd routeEnd;
		if (followCityRoute(bot, &routeEnd)) return; // route still in progress
		// #289: the route can also have been DROPPED. The mid-route [JITTER_REROLL] returns
		// !inProgress on purpose ("changed my mind"); reading that as completion logged "City route
		// complete" and ran the arrival code below -- the z-mismatch branch cleared the walk target,
		// or the locker walk started from the middle of town.
		if (routeEnd.rerolled) {
			s_routeEndReroll++;
			castLog(bot, fmt::format("IDLE: City route dropped at wp {}/{} (changed destination) -- picking a new one",
				routeEnd.idx, routeEnd.size));
			bot.followingCityRoute = false;
			bot.pendingNavDest.clear();
			bot.hasWalkTarget = false;
			bot.currentPOI = nullptr;
			return; // doActivityReroll picks the next activity once bot.nextRerollTime passes
		}
		if (routeEnd.aborted) {
			s_routeEndAbort++;
		} else {
			s_routeEndComplete++;
			if (routeEnd.idx < routeEnd.size) {
				s_routeEndMidRouteComplete++;
			}
		}
		// Route complete
		castLog(bot, routeEnd.aborted ? "IDLE: City route aborted" : "IDLE: City route complete");
		bot.followingCityRoute = false;
		bot.pendingNavDest.clear();

		// Z-mismatch recovery: if route completed but bot is on wrong z for destination,
		// walk back through the last FC to get back to the correct z, then retry routes
		if (bot.hasWalkTarget && bot.currentPos.z != bot.walkTarget.z) {
			// Clear walk target — route failed to reach correct z, don't deadlock
			bot.hasWalkTarget = false;
			bot.currentPOI = nullptr;
			auto fcIt = s_lastFcPositions.find(bot.guid);
			if (fcIt != s_lastFcPositions.end()) {
				auto& [preFcPos, postFcPos] = fcIt->second;
				castLog(bot, fmt::format("IDLE: Route z-mismatch (bot z={}, target z={}), "
					"FC recovery to ({},{},{})",
					bot.currentPos.z, bot.walkTarget.z,
					preFcPos.x, preFcPos.y, preFcPos.z));
				trackNavEvent("idle_z_mismatch", bot, 0, "", bot.townId, "",
					fmt::format("bot z={} target z={} fc_recovery", bot.currentPos.z, bot.walkTarget.z));
				startFloorChange(bot, preFcPos.z > bot.currentPos.z, preFcPos);
				bot.triedRouteSources.clear();
				s_lastFcPositions.erase(fcIt);
				return;
			}
			// No FC history — just clear and let reroll pick up
			castLog(bot, fmt::format("IDLE: Route z-mismatch (bot z={}, target z={}), no FC history, clearing target",
				bot.currentPos.z, bot.walkTarget.z));
			trackNavEvent("idle_z_mismatch", bot, 0, "", bot.townId, "",
				fmt::format("bot z={} target z={} no_fc_history", bot.currentPos.z, bot.walkTarget.z));
		}

		// Dynamic POIs (depot_outside, boat_nearby): keep hasWalkTarget so bot walks
		// the final leg from city route endpoint to the actual dynamic tile position
		if (bot.currentPOI && (bot.currentPOI->type == POIType::DEPOT_OUTSIDE ||
			(!bot.currentPOI->name.empty() && bot.currentPOI->name[0] == '_'))) {
			castLog(bot, fmt::format("IDLE: Route complete, walking to dynamic POI {} at ({},{},{})",
				bot.currentPOI->name, bot.walkTarget.x, bot.walkTarget.y, bot.walkTarget.z));
			// hasWalkTarget stays true — fallback A* below will walk the last few tiles
			return;
		}

		bot.hasWalkTarget = false;

		// Walk to depot locker if one is nearby (same as travel arrival / hunt resupply)
		auto lockerPos = findReachableDepotLocker(bot);
		if (lockerPos.x != 0) {
			bot.idleDepotTarget = lockerPos;
			bot.hasDepotTarget = true;
			s_depotWalkRetries[bot.guid] = 0;
			castLog(bot, fmt::format("IDLE: Walking to depot locker at ({},{},{})",
				lockerPos.x, lockerPos.y, lockerPos.z));
		}
		return;
	}

	// Depot dwell walk target: handle walking to PZ roam / step outside destination
	{
		auto walkIt = s_depotDwellWalkTarget.find(bot.guid);
		if (walkIt != s_depotDwellWalkTarget.end()) {
			if (!player->listWalkDir.empty()) {
				// Stale-walk guard: if walk queue has not drained in 10s, bot is blocked.
				// Clear queue and fall through to re-pathfind or cancel.
				auto& staleStart = s_staleWalkStart[bot.guid];
				if (staleStart == 0) staleStart = OTSYS_TIME();
				if (OTSYS_TIME() - staleStart < 10000) return; // Still within grace period
				castLog(bot, fmt::format("IDLE: Depot dwell walk stalled ({} steps), clearing",
					player->listWalkDir.size()));
				player->listWalkDir.clear();
				player->stopEventWalk();
				s_staleWalkStart.erase(bot.guid);
				// Fall through to re-check distance and re-pathfind or cancel
			} else {
				s_staleWalkStart.erase(bot.guid); // Walk drained naturally
			}
			Position target = walkIt->second;

			// Cancel dwell walk if target is on a different z — no FC during idle PZ roaming
			if (bot.currentPos.z != target.z) {
				castLog(bot, fmt::format("IDLE: Cancelling dwell walk to ({},{},{}) — different z, no FC in PZ idle",
					target.x, target.y, target.z));
				s_depotDwellWalkTarget.erase(walkIt);
				s_depotDwellWalkFails.erase(bot.guid);
				return;
			}

			int32_t dist = std::max(
				std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(target.x)),
				std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(target.y)));
			if (dist <= 1) {
				// Arrived at depot dwell destination
				castLog(bot, fmt::format("IDLE: Arrived at dwell target ({},{},{})", target.x, target.y, target.z));
				s_depotDwellWalkTarget.erase(walkIt);
				s_depotDwellWalkFails.erase(bot.guid);
			} else {
				if (!goToWithDoors(bot, target, 1)) {
					s_depotDwellWalkFails[bot.guid]++;
					if (s_depotDwellWalkFails[bot.guid] >= 3) {
						castLog(bot, fmt::format("IDLE: Can't reach dwell target ({},{},{}) after 3 fails, cancelling",
							target.x, target.y, target.z));
						s_depotDwellWalkTarget.erase(walkIt);
						s_depotDwellWalkFails.erase(bot.guid);
					}
				}
			}
			return;
		}
	}

	// Depot locker reroll: after waiting 20-60s at locker, decide where to dwell
	{
		auto rerollIt = s_depotLockerRerollTime.find(bot.guid);
		if (rerollIt != s_depotLockerRerollTime.end()) {
			if (OTSYS_TIME() < rerollIt->second) return; // Still waiting at locker
			s_depotLockerRerollTime.erase(rerollIt);

			// Verify bot is actually near a depot — stale timer from previous town
			bool nearDepot = false;
			for (int dx = -2; dx <= 2 && !nearDepot; dx++) {
				for (int dy = -2; dy <= 2 && !nearDepot; dy++) {
					auto t = g_game().map.getTile(Position(bot.currentPos.x + dx, bot.currentPos.y + dy, bot.currentPos.z));
					if (t && t->hasFlag(TILESTATE_DEPOT)) nearDepot = true;
				}
			}
			if (!nearDepot) {
				castLog(bot, "DEPOT: Stale locker timer, not near depot — skipping reroll");
				return;
			}

			// botDepotLockerPct: stay at the locker vs mill about outside. Duplicated at two
			// arrival sites (travel arrival and POI arrival); both read the same key so they
			// cannot drift apart the way the hardcoded 40s could.
			const int32_t lockerPct = static_cast<int32_t>(g_configManager().getNumber(BOT_DEPOT_LOCKER_PCT));
			int depotRoll = uniform_random(1, 100);
			// Remainder is split evenly between "roam to a PZ tile" and "step outside", so the
			// three branches stay coherent at ANY lockerPct. A hardcoded second bound (it was 70)
			// would silently make this branch unreachable the moment lockerPct was raised past it.
			const int32_t roamBound = lockerPct + (100 - lockerPct) / 2;
			if (depotRoll <= lockerPct) {
				castLog(bot, fmt::format("DEPOT: Staying at locker ({}%)", lockerPct));
			} else if (depotRoll <= roamBound) {
				Position pzTile = findRandomReachablePZTile(bot.currentPos);
				if (pzTile.x > 0 && pzTile.z == bot.currentPos.z) {
					s_depotDwellWalkTarget[bot.guid] = pzTile;
					s_depotDwellWalkFails[bot.guid] = 0;
					castLog(bot, fmt::format("DEPOT: Roaming to PZ tile ({},{},{})",
						pzTile.x, pzTile.y, pzTile.z));
				} else {
					castLog(bot, "DEPOT: No reachable same-z PZ tile, staying at locker");
				}
			} else {
				Position nonPzTile = findClosestNonPZTile(bot.currentPos);
				if (nonPzTile.x > 0 && nonPzTile.z == bot.currentPos.z) {
					s_depotDwellWalkTarget[bot.guid] = nonPzTile;
					s_depotDwellWalkFails[bot.guid] = 0;
					castLog(bot, fmt::format("DEPOT: Stepping outside to ({},{},{})",
						nonPzTile.x, nonPzTile.y, nonPzTile.z));
				} else {
					castLog(bot, "DEPOT: No same-z non-PZ tile found, staying at locker");
				}
			}
			return;
		}
	}

	// Handle depot locker walk (set by travel arrival or POI arrival)
	if (bot.hasDepotTarget) {
		if (!player->listWalkDir.empty()) {
			// Stale-walk guard: if walk queue stuck for >10s, clear and retry.
			auto& staleStart = s_staleWalkStart[bot.guid];
			if (staleStart == 0) staleStart = OTSYS_TIME();
			if (OTSYS_TIME() - staleStart < 10000) return;
			castLog(bot, fmt::format("DEPOT: Locker walk stalled ({} steps), clearing",
				player->listWalkDir.size()));
			player->listWalkDir.clear();
			player->stopEventWalk();
			s_staleWalkStart.erase(bot.guid);
		} else {
			s_staleWalkStart.erase(bot.guid);
		}

		// Track walk retries — after 5 idle ticks, blacklist locker and try a new one
		s_depotWalkRetries[bot.guid]++;
		if (s_depotWalkRetries[bot.guid] > 5) {
			blacklistDepotLocker(bot.guid, bot.idleDepotTarget);
			if (s_depotBlacklist[bot.guid].size() >= 5) {
				castLog(bot, "DEPOT: Tried 5 lockers, giving up until reroll");
				bot.hasDepotTarget = false;
				clearDepotBlacklist(bot.guid);
				return;
			}
			Position newLocker = findReachableDepotLocker(bot);
			if (newLocker.x != 0) {
				castLog(bot, fmt::format("DEPOT: Retrying with locker {}/5 at ({},{},{})",
					s_depotBlacklist[bot.guid].size() + 1,
					newLocker.x, newLocker.y, newLocker.z));
				bot.idleDepotTarget = newLocker;
				s_depotWalkRetries[bot.guid] = 0;
			} else {
				castLog(bot, "DEPOT: No more lockers available, giving up until reroll");
				bot.hasDepotTarget = false;
				clearDepotBlacklist(bot.guid);
				return;
			}
		}

		// If locker is on a different z-level, trigger floor change first
		if (bot.currentPos.z != bot.idleDepotTarget.z && bot.fcState == FloorChangeState::NONE) {
			bool goDown = bot.idleDepotTarget.z > bot.currentPos.z;
			castLog(bot, fmt::format("DEPOT: Locker at z={}, bot at z={}, triggering floor change {}",
				bot.idleDepotTarget.z, bot.currentPos.z, goDown ? "DOWN" : "UP"));
			startFloorChange(bot, goDown, bot.idleDepotTarget);
			return;
		}
		if (bot.fcState != FloorChangeState::NONE) return;

		int32_t dist = std::max(
			std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(bot.idleDepotTarget.x)),
			std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(bot.idleDepotTarget.y)));
		if (dist <= 1 && bot.currentPos.z == bot.idleDepotTarget.z) {
			// Adjacent to locker — wait 20-60s then reroll where to dwell
			bot.hasDepotTarget = false;
			clearDepotBlacklist(bot.guid);
			int32_t waitSecs = uniform_random(20, 60);
			s_depotLockerRerollTime[bot.guid] = OTSYS_TIME() + waitSecs * 1000LL;
			castLog(bot, fmt::format("DEPOT: Arrived at locker, waiting {}s before reroll", waitSecs));
		} else {
			GoToDirectFirstScope directFirst; // #119: depot walk -- opt in
			if (!goTo(bot, bot.idleDepotTarget, 1)) {
				s_depotWalkRetries[bot.guid] += 2; // taken or out of reach: soon another locker
			}
		}
		return;
	}

	// For all other idle actions, wait if still walking
	if (!player->listWalkDir.empty()) {
		// Planner walk that has stopped making progress. This check MUST be here rather than
		// inside planScopedWalk: the branch below returns while a walk is queued, so the
		// planner is never called mid-walk and could never observe its own stall.
		//
		// A failed autowalk step is not dropped by the server — creature.cpp re-issues the same
		// blocked step indefinitely and only sends the player a cancel message, which a bot has
		// no client to receive. So without this a bot that walks into a closed door retries it
		// forever and doIdle returns forever; nothing else notices until the 2-minute stale-target
		// guard. Re-deriving picks the door up as a DOOR waypoint and opens it.
		if (isPlannerWalk(bot) && plannerWalkBlocked(bot, player)) {
			castLog(bot, fmt::format("PLAN: walk stalled at ({},{},{}) — re-deriving route to ({},{},{})",
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
				bot.walkTarget.x, bot.walkTarget.y, bot.walkTarget.z));
			plannerReplan(bot, player);
			// Fall through — the walk queue is now empty, so this tick re-plans immediately.
		} else
		// Safety: if no active walk target and walk queue has been stale for >5s, clear it
		if (!bot.hasWalkTarget && !bot.followingCityRoute) {
			auto& staleStart = s_staleWalkStart[bot.guid];
			if (staleStart == 0) staleStart = OTSYS_TIME();
			if (OTSYS_TIME() - staleStart > 5000) {
				castLog(bot, fmt::format("IDLE: Clearing stale walk queue ({} steps, no target)",
					player->listWalkDir.size()));
				// #391: was it left by an engine teleport? stuck=1 (still on the landing tile) is the #391
				// signature; the 5-min [TP_WALK] staleAfterTp counts those (acceptance: 0).
				tpWalk5m_.staleClears++;
				if (auto tp = lastEngineTp_.find(bot.guid); tp != lastEngineTp_.end()
				    && OTSYS_TIME() - tp->second.ms <= TP_WALK_STALE_WINDOW_MS) {
					const bool stuck = player->getPosition() == tp->second.landing;
					if (stuck) tpWalk5m_.staleAfterTp++;
					botlog::debug("[TP_WALK] stale bot='{}' steps={} sinceTpMs={} tpSite={} stuck={} state={} at=({},{},{})",
						bot.name, player->listWalkDir.size(), OTSYS_TIME() - tp->second.ms, tp->second.site, stuck ? 1 : 0,
						botStateName(bot.state), bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
				}
				player->listWalkDir.clear();
				player->stopEventWalk();
				s_staleWalkStart.erase(bot.guid);
				// Fall through to reroll check below
			} else {
				return; // Still within grace period — let walk drain naturally
			}
		} else {
			s_staleWalkStart.erase(bot.guid); // Active target — reset timer
			return;
		}
	} else {
		s_staleWalkStart.erase(bot.guid); // Walk queue empty — reset timer
	}

	// Arrival for a planner walk that has NO POI behind it — i.e. `/cavebot goto`.
	//
	// The POI arrival check below is gated on `bot.currentPOI`, which the goto command explicitly
	// sets to nullptr. Nothing else consumes the walk target, so the bot reaches the tile and then
	// keeps re-deciding to walk there every tick; the only thing that ever ends it is the 2-minute
	// stale-target guard. Two visible symptoms, both reported: the walk never "finishes", and
	// moving or teleporting the bot makes it immediately set off for the old target again.
	//
	// Scoped to isPlannerWalk deliberately. `hasWalkTarget && !currentPOI` is NOT specific enough:
	// bot_hunt.cpp's depot-recovery walk clears currentPOI and then sets walkTarget (bot_hunt.cpp
	// ~921-932), so a generic no-POI arrival rule would silently consume that walk too.
	// BOT_HOUSE_VISIT arrival. Deliberately ahead of BOTH arrival blocks below and gated only on
	// the run, not on currentPOI: a POI-driven visit has one and a forced `/cavebot house` does
	// not, and both need the same exact-tile test. Consumes the tick when it acts.
	if (bot.hasWalkTarget && isHouseVisiting(bot.guid) && tryHouseArrival(bot)) {
		return;
	}

	// BOT_SHRINE_IDLE arrival. Same placement and the same reasoning as the house hook directly
	// above: ahead of BOTH arrival blocks below, and gated on the run rather than on currentPOI,
	// because a POI-driven visit has one and a forced `/cavebot <bot> shrine` does not, and both
	// need the same EXACT-tile test. A shrine visit reserves one specific tile so the bot can face
	// the furniture, so the 3-tile tolerance below would start the visit looking at a wall.
	if (bot.hasWalkTarget && isShrineVisiting(bot.guid) && tryShrineArrival(bot)) {
		return;
	}

	// BOT_AMBIENT_ROAM. Both calls sit HERE, ahead of the generic planner-arrival block below,
	// and that placement is load-bearing rather than stylistic:
	//
	//  * tryRoamArrival must see hasWalkTarget still TRUE. The block below consumes the walk and
	//    the planner claim on arrival, so an arrival hook placed after it would find both already
	//    gone and could no longer tell "the leg succeeded" from "the leg was torn away" — which
	//    would end every session on the tick it arrived.
	//  * roamDriveWalk carries the monster self-defense, and it must run before anything that can
	//    end a session, or a bot gets released for standing still while it is in fact fighting.
	if (isRoaming(bot.guid)) {
		if (bot.hasWalkTarget && tryRoamArrival(bot)) return;
		if (roamDriveWalk(bot)) return;
	}

	// A house visit driven by `/cavebot <bot> house` also has no POI behind it, and this block's
	// 3-tile tolerance would consume its walk while the bot is still OUTSIDE the house — the run
	// would then sit in s_houseRuns holding a tile, a dummy and an occupancy slot for a visit that
	// never starts. Observed live: the bot stopped two tiles from its target, this branch declared
	// "arrived at goto target", and the visit silently evaporated. The house path does its own
	// exact-tile arrival further down; keep this one off it.
	// #275: a staged in-view walk-in arriving where the bot was when it woke. Ahead of the generic
	// goto arrival below, which would consume the walk and leave a dweller standing IDLE.
	if (!s_inViewWalkIn.empty() && tryInViewWalkInArrival(bot)) {
		return;
	}
	if (bot.hasWalkTarget && !bot.currentPOI && isPlannerWalk(bot) && !isHouseVisiting(bot.guid)
		&& !isShrineVisiting(bot.guid)
		&& isAtPosition(bot.currentPos, bot.walkTarget, POI_ARRIVAL_DIST)
		&& bot.currentPos.z == bot.walkTarget.z) {
		// BOT_SUPPLY_REALISM: a fishing trip's RETURN leg lands here (no POI, planner-claimed).
		// Matched on the phase AND the exact target, never on "this bot has a fishing run":
		// this block is shared with `/cavebot goto`, which is not an interruption hook, so an
		// admin retargeting a bot mid-session would otherwise be read as "trip complete" and
		// log the wrong coordinates.
		if (auto fr = s_fishing.find(bot.guid);
			fr != s_fishing.end() && fr->second.phase == FishPhase::RETURNING
			&& bot.walkTarget == fr->second.home) {
			castLog(bot, fmt::format("FISH: home at ({},{},{}) — trip complete",
				bot.walkTarget.x, bot.walkTarget.y, bot.walkTarget.z));
			botlog::debug("[BotFish] guid={} name='{}' home — trip complete", bot.guid, bot.name);
			clearFishingRun(bot.guid); // also drops the planner claim and normalizes dwellUntil
			bot.hasWalkTarget = false;
			bot.pendingNavDest.clear();
			bot.pathFailCount = 0;
			bot.consecutivePOIFails = 0;
			s_walkTargetTimer.erase(bot.guid);
			return;
		}
		castLog(bot, fmt::format("IDLE: Arrived at goto target ({},{},{})",
			bot.walkTarget.x, bot.walkTarget.y, bot.walkTarget.z));
		bot.hasWalkTarget = false;
		bot.pendingNavDest.clear();
		bot.pathFailCount = 0;
		bot.consecutivePOIFails = 0;
		s_walkTargetTimer.erase(bot.guid);
		clearPlannerWalk(bot.guid);
		return;
	}

	// Check POI arrival
	//
	// The shrine types are excluded here, TYPE-QUALIFIED rather than on isShrineVisiting alone.
	// This block declares "arrived" at POI_ARRIVAL_DIST (3), which for a shrine would clear
	// currentPOI and hasWalkTarget and start a GENERIC dwell up to three tiles off the reserved
	// tile — leaving the run stranded in APPROACH holding its claim, since tryShrineArrival above
	// is gated on hasWalkTarget and would never get another chance. Qualifying on the POI type as
	// well as the run means a stale run cannot suppress this block for an unrelated arrival (a
	// WATER walk, say) and starve the fishing intercept further down.
	const bool shrinePoiArrival = bot.currentPOI
		&& (bot.currentPOI->type == POIType::REWARD_SHRINE
		    || bot.currentPOI->type == POIType::IMBUING_SHRINE)
		&& isShrineVisiting(bot.guid);
	// #480: the same exclusion for a HOUSE visit. tryHouseArrival above returns false while the bot is
	// inside but still closing the last tiles ("keep closing"), and this 3-tile test then declared the
	// visit "arrived" in the same tick: a generic dwell started, hasWalkTarget was cleared and the run
	// stayed in APPROACH with its settle deadline armed. Nothing else ended it, so it rode along through
	// the next travel and fired `settle_timeout` on the bot's next walk 10 minutes later, in another
	// town -- clearing that walk and stranding the bot IDLE for 3+ hours (Seromady, Feyrist, 12-05).
	// The house walk is ended by tryHouseArrival (exact tile / settle deadline) or the stale guard.
	const bool housePoiArrival = bot.currentPOI && bot.currentPOI->type == POIType::HOUSE
		&& isHouseVisiting(bot.guid);
	if (bot.hasWalkTarget && bot.currentPOI && !shrinePoiArrival && !housePoiArrival) {
		bool arrived = isAtPosition(bot.currentPos, bot.walkTarget, POI_ARRIVAL_DIST) &&
			bot.currentPos.z == bot.walkTarget.z;
		if (arrived) {
			// Adventurer's Stone POI: instead of dwelling, kick off the dungeon trip.
			// startAdventurerStoneTrip() validates PZ + temple range + not pz-locked;
			// on failure, fall through to normal dwell so the bot idles at the temple
			// like a regular Temple POI (next POI roll will retry the trip naturally).
			if (bot.currentPOI->type == POIType::ADVENTURER_STONE) {
				if (startAdventurerStoneTrip(bot)) {
					bot.hasWalkTarget = false;
					bot.pendingNavDest.clear();
					bot.currentPOI = nullptr;
					bot.pathFailCount = 0;
					bot.consecutivePOIFails = 0;
					return;
				}
				// fall through to normal dwell
			}
			// Social NPC visit: greet on arrival, exactly like the boat-captain path does, then
			// let the dwell below hold the bot at the counter for a while. The tile claim is
			// released here rather than at dwell end — once the bot is physically standing on it,
			// resolveNpcApproach's occupancy check already keeps other bots off it.
			if (bot.currentPOI->type == POIType::NPC) {
				auto nvIt = s_pendingNpcVisit.find(bot.guid);
				if (nvIt != s_pendingNpcVisit.end()) {
					if (auto p = bot.getPlayer()) {
						greetVisitedNpc(bot, p, nvIt->second);
					}
					s_pendingNpcVisit.erase(nvIt);
				}
				releaseNpcApproach(bot.guid);
			}
			// BOT_SUPPLY_REALISM: a WATER POI is the shoreline stand tile. Start the fishing run
			// instead of dwelling generically — without this branch the arrival falls through to
			// the tail below, the bot dwells like any other POI, and no fishing ever happens.
			// Returns early like ADVENTURER_STONE does, so it replicates the tail's cleanup.
			// startFishingRun also holds dwellUntil open past the session (doDwelling's tail is
			// the sole authority for leaving DWELLING and knows nothing about the run).
			if (bot.currentPOI->type == POIType::WATER) {
				startFishingRun(bot);
				bot.hasWalkTarget = false;
				bot.pendingNavDest.clear();
				bot.currentPOI = nullptr;
				bot.pathFailCount = 0;
				bot.consecutivePOIFails = 0;
				clearPlannerWalk(bot.guid);
				bot.state = BotAIState::DWELLING;
				// startFishingRun bails (leaving no run) when it can't find water adjacent; in
				// that case dwellUntil was never stretched, so fall back to an ordinary dwell so
				// the bot doesn't sit on a zero timer.
				if (!isFishing(bot.guid)) {
					bot.dwellUntil = OTSYS_TIME() + uniform_random(
						g_configManager().getNumber(BOT_DWELL_NPC_MIN_SEC),
						g_configManager().getNumber(BOT_DWELL_NPC_MAX_SEC)) * 1000;
				}
				return;
			}
			// NPC and SHOP POIs get shorter dwell times
			bool isShortDwell = (bot.currentPOI->type == POIType::NPC || bot.currentPOI->type == POIType::SHOP);
			int dwellTime = isShortDwell
				? uniform_random(g_configManager().getNumber(BOT_DWELL_NPC_MIN_SEC), g_configManager().getNumber(BOT_DWELL_NPC_MAX_SEC))
				: uniform_random(g_configManager().getNumber(BOT_DWELL_POI_MIN_SEC), g_configManager().getNumber(BOT_DWELL_POI_MAX_SEC));
			castLog(bot, fmt::format("IDLE: Arrived at {}, dwelling for {}s{}",
				bot.currentPOI->name, dwellTime, isShortDwell ? " (short)" : ""));
			bot.hasWalkTarget = false;
			bot.pendingNavDest.clear();   // route was for getting here; destination consumed
			bot.currentPOI = nullptr;
			bot.pathFailCount = 0;
			bot.consecutivePOIFails = 0;
			clearPlannerWalk(bot.guid);   // arrived — release the planner claim and its hop plan
			bot.dwellUntil = OTSYS_TIME() + dwellTime * 1000;
			bot.state = BotAIState::DWELLING;
			return;
		}
	}

	// Autonomous activity reroll — picks next activity when idle
	if (!bot.hasWalkTarget) {
		if ((bot.tickCounter % 100) == 0) {  // check every ~10s (cooldown is 60s anyway)
			doActivityReroll(bot);
		}
		return;
	}

	// Try city route for navigate command (pendingNavDest set by reroll or /cavebot navigate)
	if (!bot.followingCityRoute && !bot.pendingNavDest.empty()) {
		if (startCityRoute(bot, "", bot.pendingNavDest)) {
			// Check if already near the last waypoint — skip the route
			if (!bot.cityRouteWps.empty()) {
				auto& lastWp = bot.cityRouteWps.back().pos;
				int32_t distToEnd = std::max(
					std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(lastWp.x)),
					std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(lastWp.y)));
				if (distToEnd <= 5 && bot.currentPos.z == lastWp.z) {
					castLog(bot, fmt::format("IDLE: Already near route end ({},{},{}), skipping",
						lastWp.x, lastWp.y, lastWp.z));
					std::string dest = bot.lastRouteDestination;
					bot.followingCityRoute = false;
					bot.cityRouteWps.clear();
					bot.cityRouteIdx = 0;
					bot.pendingNavDest.clear();
					// Trigger depot locker walk if dest was "depot"
					if (dest == "depot") {
						auto lockerPos = findReachableDepotLocker(bot);
						if (lockerPos.x != 0) {
							bot.idleDepotTarget = lockerPos;
							bot.hasDepotTarget = true;
							s_depotWalkRetries[bot.guid] = 0;
						}
					}
					bot.hasWalkTarget = false;
					return;
				}
			}
			castLog(bot, fmt::format("IDLE: Using city route to '{}'", bot.pendingNavDest));
			bot.pendingNavDest.clear();
		} else {
			castLog(bot, fmt::format("IDLE: No city route to '{}', using direct pathfinding", bot.pendingNavDest));
			bot.pendingNavDest.clear();
		}
	}

	// Safety: clear stale walkTarget after no progress for the budget below.
	if (bot.hasWalkTarget && !bot.followingCityRoute) {
		uint64_t targetHash = static_cast<uint64_t>(bot.walkTarget.x)
			+ static_cast<uint64_t>(bot.walkTarget.y) * 65536
			+ static_cast<uint64_t>(bot.walkTarget.z) * 65536 * 65536;
		auto& walkTimer = s_walkTargetTimer[bot.guid];
		// Planner walks get double. NPC visits are now eligible town-wide (up to 150 tiles and 7
		// floors), and at roughly 300ms per tile such a walk plus its floor changes does not fit
		// in 2 minutes — the guard would abandon journeys that are progressing perfectly well.
		const int64_t walkBudgetMs = isPlannerWalk(bot) ? 240000 : 120000;
		if (walkTimer.first != targetHash) {
			walkTimer = {targetHash, OTSYS_TIME()};
		} else if (OTSYS_TIME() - walkTimer.second > walkBudgetMs) {
			castLogError(bot, fmt::format("IDLE: Stale walkTarget timeout ({}s) at ({},{},{}) — clearing",
				walkBudgetMs / 1000, bot.walkTarget.x, bot.walkTarget.y, bot.walkTarget.z));
			trackNavEvent("idle_stale_target", bot, 0, "", bot.townId, "",
				fmt::format("target ({},{},{})", bot.walkTarget.x, bot.walkTarget.y, bot.walkTarget.z));
			bot.hasWalkTarget = false;
			bot.pendingNavDest.clear();
			bot.currentPOI = nullptr;
			bot.pathFailCount = 0;
			s_walkTargetTimer.erase(bot.guid);
			// The planner claim self-invalidates once walkTarget changes, but the hop plan and
			// synthetic leg it owns would survive; drop them with the walk that created them.
			// clearFishingRun is a superset of clearPlannerWalk: a fishing walk that goes stale
			// here never reached startFishingRun, so the stand+water claim taken at selection
			// time would otherwise sit for the full FISH_CLAIM_MS with nothing behind it.
			clearFishingRun(bot.guid);
			endHouseVisit(bot.guid, "stale");
			// Blacklist BEFORE ending: the stale path is the one that does NOT touch visitedPOIs,
			// so without recording the shrine here the same bot re-picks the same unreachable
			// shrine on the very next reroll and burns another four-minute walk, forever.
			if (auto sit = s_shrineRuns.find(bot.guid); sit != s_shrineRuns.end()) {
				blacklistShrine(bot.guid, sit->second.shrine);
			}
			endShrineVisit(bot.guid, "stale");
			return;
		}
	}

	// Fallback: raw A* pathfinding to walk target (NOT when following a city route — route handles its own nav)
	if (bot.hasWalkTarget && !bot.followingCityRoute) {
		// #166: waiting for a bot in the way to clear it (queued behind it / it is stepping aside).
		if (yieldWaiting(bot.guid, OTSYS_TIME())) {
			return;
		}
		// goToClosest, not goToWithDoors: walk right up to the destination when the map allows
		// it instead of always stopping at the default 3 tiles. Matters most for NPC visits —
		// standing 3 tiles off every shopkeeper reads as robotic; a real player steps up to the
		// counter. Degrades to 3 automatically when the near tiles are taken or unreachable, and
		// only tightens once the bot is already close, so the long walk in costs nothing extra.
		// The scoped route planner takes over ONLY for the two walks that claimed it (an admin
		// `goto`, or an NPC visit) and only while the claim still matches this exact target.
		// Everything else — depot recovery, temple returns, shops, boats — keeps the generic
		// path, which is the whole point of the split.
		// A house visit asks for the EXACT tile (maxDist 0), not the usual 3. Its arrival test is
		// exact, so a planner that stops three tiles short would leave the bot waiting out the
		// settle deadline and then idling somewhere it did not choose — with the sub-activity it
		// walked there for dropped.
		const bool navStarted = isPlannerWalk(bot)
			? [&] {
				// #410: the planner walk (an NPC visit or an admin goto): its door search / leg flood
				// is `poi`; A* and the z-planner inside keep `path` / `zplan`.
				BotCostScope costScope(BCB_POI);
				const uint64_t planBegin = botMonoUs();
				const Position planFrom = bot.currentPos;
				const bool started = planScopedWalk(bot, bot.walkTarget,
					(isHouseVisiting(bot.guid) || isShrineVisiting(bot.guid)) ? 0 : 3);
				if (const uint64_t us = botMonoUs() - planBegin; us >= 10000) {
					botlog::slow(static_cast<int64_t>(us / 1000), "[SCOPED_PLAN_SLOW] bot='{}' from=({},{},{}) to=({},{},{}) started={} total={:.1f}ms",
						bot.name, planFrom.x, planFrom.y, planFrom.z, bot.walkTarget.x, bot.walkTarget.y, bot.walkTarget.z,
						started ? 1 : 0, us / 1000.0);
				}
				return started;
			}()
			: [&] {
				GoToDirectFirstScope directFirst; // #119: idle/POI walk -- opt in
				return goToClosest(bot, bot.walkTarget);
			}();
		if (bot.verboseLog) {
			// goToClosest returning true only means a walk/plan was STARTED. A bot that reports
			// success every tick while its position never changes is the signature of a nav that
			// hands off (e.g. to the FC machine) without anything actually executing, which is
			// otherwise completely silent.
			castLog(bot, fmt::format("IDLE-NAV: {}({},{},{}) -> {} | pos=({},{},{}) fc={} fails={} queued={}",
				isPlannerWalk(bot) ? "planScopedWalk" : "goToClosest",
				bot.walkTarget.x, bot.walkTarget.y, bot.walkTarget.z, navStarted ? "started" : "FAILED",
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
				static_cast<int>(bot.fcState), bot.pathFailCount,
				player->listWalkDir.size()));
		}
		// "started" with an EMPTY walk queue is the lie that hides a dead planner leg: the
		// planner reports success, nothing is queued, the bot never moves, and because
		// navStarted is true neither pathFailCount nor the stall detector (which needs a
		// non-empty queue) ever engages. Deliberately NOT gated behind verboseLog and
		// deliberately at error level — the whole value is catching bots nobody is watching.
		// pendingWalkPauseEventId is excluded because a deferred walk is a real, intended pause.
		if (navStarted && player->listWalkDir.empty() && bot.pendingWalkPauseEventId == 0
		    && !zPlanWaiting(bot.guid)) { // waiting on a deferred z-plan is not a wedged walk (#116)
			noteNavStartedButIdle(bot);
		} else {
			s_navStartedButIdle.erase(bot.guid);
		}
		if (!navStarted) {
			tryAttackBlockingMonster(bot);
			// #166: name what is in the way when it is a player/bot (or a magic wall).
			const BotBlockProbe& blockPr = probeBotBlocker(bot, bot.walkTarget, 3);
			noteBotBlocked(bot, "idle", bot.walkTarget, blockPr);
			const bool blockedByBot = blockPr.kind == BotBlockProbe::Kind::CREATURE && blockPr.blockerIsBot;
			// #166 fix: a bot in the way is not "unreachable" -- close up behind it or have it step
			// aside, and do not charge the failure that would end in give-up + re-roll.
			if (blockedByBot && resolveBotBlock(bot, blockPr, "idle") != BotYieldResult::NONE) {
				return;
			}
			bot.pathFailCount++;
			// NPC squeeze: same guarded mechanism as followWaypoints. Direct-nav to a POI
			// (temple/NPC/shop) gives up fast (>=3), so attempt the squeeze before that —
			// the helper only acts when an NPC is the chokepoint with open ground beyond,
			// and resets pathFailCount on success so the bot keeps progressing.
			if (bot.pathFailCount >= 2 && tryStepPastBlockingNpc(bot, bot.walkTarget)) {
				bot.pathFailCount = 0;
				return;
			}
			if (bot.pathFailCount >= 3) {
				castLogError(bot, fmt::format("IDLE: Can't reach {} after {} fails, giving up",
					bot.currentPOI ? bot.currentPOI->name : "target", bot.pathFailCount));
				// #166 acceptance: no bot gives up >3 re-rolls in a row because another BOT blocks it.
				if (blockedByBot) {
					const int32_t streak = ++s_blockGiveupStreak[bot.guid];
					s_block60sGiveups++;
					botlog::debug("[BOT_BLOCKED] giveup bot='{}' guid={} streak={} pos=({},{},{}) dest=({},{},{})",
						bot.name, bot.guid, streak, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
						bot.walkTarget.x, bot.walkTarget.y, bot.walkTarget.z);
				} else {
					s_blockGiveupStreak.erase(bot.guid);
				}
				if (bot.currentPOI) bot.visitedPOIs.insert(bot.currentPOI->name);
				bot.hasWalkTarget = false;
				bot.pendingNavDest.clear();
				bot.currentPOI = nullptr;
				// Superset of clearPlannerWalk — also drops the stand+water claim a fishing
				// walk took at selection time but never got to use.
				clearFishingRun(bot.guid);
				endHouseVisit(bot.guid, "giveup");
				if (auto sit = s_shrineRuns.find(bot.guid); sit != s_shrineRuns.end()) {
					blacklistShrine(bot.guid, sit->second.shrine);
				}
				endShrineVisit(bot.guid, "giveup");
				bot.consecutivePOIFails++;
				// An event run walks its own goals (bot_event.cpp): its give-ups are the run's to judge,
				// never a recovery teleport home (scale run 1: two cake eaters ported off the isle).
				if (bot.consecutivePOIFails >= STUCK_THRESHOLD && !ownedByRun(bot.guid)) {
					if (!pzLocked) {
						if (!findNearestRecoveryRoute(bot)) {
							castLogError(bot, "IDLE: Too many fails, teleporting to temple");
							teleportToTemple(bot);
						}
					} else {
						castLogError(bot, "IDLE: Too many fails but PZ-locked, standing still");
					}
					bot.consecutivePOIFails = 0;
					bot.visitedPOIs.clear();
				}
			}
		} else {
			bot.pathFailCount = 0;
			s_blockGiveupStreak.erase(bot.guid);
			s_yieldBlockedSince.erase(bot.guid);
		}
	}
}

// ============================================================================
// DWELLING state
// ============================================================================

void BotEngine::doDwelling(BotState& bot) {
	auto player = bot.getPlayer();
	if (!player) return;

	// BOT_PARTY_INVITE_RENDEZVOUS: defensive twin of the doIdle preempt. Enrolment forces IDLE,
	// but a wake can restore DWELLING (observed: a woken member came back state=2), and every
	// dwell walk below would pull it away from its leader.
	if (!s_rvMember.empty() && s_rvMember.count(bot.guid) > 0) {
		if (handleAssemblyStaging(bot)) return;
	}

	// #87: sparring owns the tick (the spar may have started from this dwell).
	if (!s_sparByGuid.empty() && handleSpar(bot)) return;

	// Vigilante: scan for PKers (DWELLING state)
	checkVigilante(bot);
	if (bot.state != BotAIState::DWELLING) return;

	// #87: the depot dwell is where most spars start.
	checkSparStart(bot);
	if (isSparring(bot.guid)) return;

	// PZ-blocked roaming (Feature 2): mill around non-PZ space while pz-locked instead of the
	// depot-anchored dwell walks below (which would route into a PZ).
	if (handlePzRoam(bot)) return;

	// BOT_LIVENESS_PACK Phase C: turn-in-place / chat / micro-actions.
	// All sub-behaviors are no-ops if their gates fail (combat, walking, FC,
	// dummy training). Safe to call unconditionally from every dwelling tick.
	tickLivenessBehaviors(bot);
	// Idle litter drop (drop-only, once per wake) — self-gates on stop/errand state.
	maybeFidgetDrop(bot);

	// BOT_SUPPLY_REALISM: drive an active fishing session. Placed HERE, ahead of the four
	// unconditional early-returns below (dwell walk target, locker reroll, hasDepotTarget, and
	// handlePzRoam above) — any of which would otherwise starve it for as long as that state
	// takes to resolve. Returns true while it owns the tick.
	if (tickFishingRun(bot)) {
		return;
	}
	// BOT_AMBIENT_ROAM: same early slot, for the same reason as the two neighbours — the four
	// unconditional early-returns below (dwell walk target, locker reroll, depot target) would
	// starve the next-leg picker, and the dwell tail further down would fire its own IDLE
	// transition first and hand the bot to the activity reroll, ending the session by accident.
	if (tickRoamSession(bot)) {
		return;
	}
	// BOT_HOUSE_VISIT: same early slot, for the same reason — the four unconditional early-returns
	// below would starve an active house visit, and since startHouseVisit holds dwellUntil open a
	// starved run would never reach the tail that ends it either. Also carries the displacement
	// guard (kicked by an ownership transfer, teleported by a GM), which must run even on the ticks
	// where the run itself has nothing to do.
	if (tickHouseVisit(bot)) {
		return;
	}
	// BOT_SHRINE_IDLE: same early slot, same reason as its three neighbours — startShrineVisit
	// holds dwellUntil open past the idle window, so a run starved by the unconditional
	// early-returns below would never reach the tail that ends it. Also carries the displacement
	// guard, which must run even on ticks where the visit itself has nothing to do.
	if (tickShrineVisit(bot)) {
		return;
	}

	// Depot dwell walk target: handle walking to PZ roam / step outside destination
	{
		auto walkIt = s_depotDwellWalkTarget.find(bot.guid);
		if (walkIt != s_depotDwellWalkTarget.end()) {
			if (!player->listWalkDir.empty()) return; // Still walking
			Position target = walkIt->second;

			// Cancel dwell walk if target is on a different z — no FC during dwelling PZ roaming
			if (bot.currentPos.z != target.z) {
				castLog(bot, fmt::format("DWELLING: Cancelling dwell walk to ({},{},{}) — different z, no FC in PZ dwell",
					target.x, target.y, target.z));
				s_depotDwellWalkTarget.erase(walkIt);
				s_depotDwellWalkFails.erase(bot.guid);
				return;
			}

			int32_t dist = std::max(
				std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(target.x)),
				std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(target.y)));
			if (dist <= 1) {
				castLog(bot, fmt::format("DWELLING: Arrived at dwell target ({},{},{})", target.x, target.y, target.z));
				s_depotDwellWalkTarget.erase(walkIt);
				s_depotDwellWalkFails.erase(bot.guid);
			} else {
				if (!goToWithDoors(bot, target, 1)) {
					s_depotDwellWalkFails[bot.guid]++;
					if (s_depotDwellWalkFails[bot.guid] >= 3) {
						castLog(bot, fmt::format("DWELLING: Can't reach dwell target ({},{},{}) after 3 fails, cancelling",
							target.x, target.y, target.z));
						s_depotDwellWalkTarget.erase(walkIt);
						s_depotDwellWalkFails.erase(bot.guid);
					}
				}
			}
			return;
		}
	}

	// Depot locker reroll: after waiting 20-60s at locker, decide where to dwell
	{
		auto rerollIt = s_depotLockerRerollTime.find(bot.guid);
		if (rerollIt != s_depotLockerRerollTime.end()) {
			if (OTSYS_TIME() < rerollIt->second) return; // Still waiting at locker
			s_depotLockerRerollTime.erase(rerollIt);

			// Verify bot is actually near a depot — stale timer from previous town
			bool nearDepot = false;
			for (int dx = -2; dx <= 2 && !nearDepot; dx++) {
				for (int dy = -2; dy <= 2 && !nearDepot; dy++) {
					auto t = g_game().map.getTile(Position(bot.currentPos.x + dx, bot.currentPos.y + dy, bot.currentPos.z));
					if (t && t->hasFlag(TILESTATE_DEPOT)) nearDepot = true;
				}
			}
			if (!nearDepot) {
				castLog(bot, "DEPOT: Stale locker timer, not near depot — skipping reroll");
				return;
			}

			// botDepotLockerPct: stay at the locker vs mill about outside. Duplicated at two
			// arrival sites (travel arrival and POI arrival); both read the same key so they
			// cannot drift apart the way the hardcoded 40s could.
			const int32_t lockerPct = static_cast<int32_t>(g_configManager().getNumber(BOT_DEPOT_LOCKER_PCT));
			int depotRoll = uniform_random(1, 100);
			// Remainder is split evenly between "roam to a PZ tile" and "step outside", so the
			// three branches stay coherent at ANY lockerPct. A hardcoded second bound (it was 70)
			// would silently make this branch unreachable the moment lockerPct was raised past it.
			const int32_t roamBound = lockerPct + (100 - lockerPct) / 2;
			if (depotRoll <= lockerPct) {
				castLog(bot, fmt::format("DEPOT: Staying at locker ({}%)", lockerPct));
			} else if (depotRoll <= roamBound) {
				Position pzTile = findRandomReachablePZTile(bot.currentPos);
				if (pzTile.x > 0 && pzTile.z == bot.currentPos.z) {
					s_depotDwellWalkTarget[bot.guid] = pzTile;
					s_depotDwellWalkFails[bot.guid] = 0;
					castLog(bot, fmt::format("DEPOT: Roaming to PZ tile ({},{},{})",
						pzTile.x, pzTile.y, pzTile.z));
				} else {
					castLog(bot, "DEPOT: No reachable same-z PZ tile, staying at locker");
				}
			} else {
				Position nonPzTile = findClosestNonPZTile(bot.currentPos);
				if (nonPzTile.x > 0 && nonPzTile.z == bot.currentPos.z) {
					s_depotDwellWalkTarget[bot.guid] = nonPzTile;
					s_depotDwellWalkFails[bot.guid] = 0;
					castLog(bot, fmt::format("DEPOT: Stepping outside to ({},{},{})",
						nonPzTile.x, nonPzTile.y, nonPzTile.z));
				} else {
					castLog(bot, "DEPOT: No same-z non-PZ tile found, staying at locker");
				}
			}
			return;
		}
	}

	if (bot.hasDepotTarget) {
		if (!player->listWalkDir.empty()) return;

		// Track walk retries — after 5 idle ticks, blacklist locker and try a new one
		s_depotWalkRetries[bot.guid]++;
		if (s_depotWalkRetries[bot.guid] > 5) {
			blacklistDepotLocker(bot.guid, bot.idleDepotTarget);
			if (s_depotBlacklist[bot.guid].size() >= 5) {
				castLog(bot, "DEPOT: Tried 5 lockers, giving up until reroll");
				bot.hasDepotTarget = false;
				clearDepotBlacklist(bot.guid);
				return;
			}
			Position newLocker = findReachableDepotLocker(bot);
			if (newLocker.x != 0) {
				castLog(bot, fmt::format("DEPOT: Retrying with locker {}/5 at ({},{},{})",
					s_depotBlacklist[bot.guid].size() + 1,
					newLocker.x, newLocker.y, newLocker.z));
				bot.idleDepotTarget = newLocker;
				s_depotWalkRetries[bot.guid] = 0;
			} else {
				castLog(bot, "DEPOT: No more lockers available, giving up until reroll");
				bot.hasDepotTarget = false;
				clearDepotBlacklist(bot.guid);
				return;
			}
		}

		// If locker is on a different z-level, trigger floor change first
		if (bot.currentPos.z != bot.idleDepotTarget.z && bot.fcState == FloorChangeState::NONE) {
			bool goDown = bot.idleDepotTarget.z > bot.currentPos.z;
			castLog(bot, fmt::format("DEPOT: Locker at z={}, bot at z={}, triggering floor change {}",
				bot.idleDepotTarget.z, bot.currentPos.z, goDown ? "DOWN" : "UP"));
			startFloorChange(bot, goDown, bot.idleDepotTarget);
			return;
		}
		// If floor change is in progress, let it complete
		if (bot.fcState != FloorChangeState::NONE) return;

		int32_t dist = std::max(
			std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(bot.idleDepotTarget.x)),
			std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(bot.idleDepotTarget.y)));
		if (dist <= 1 && bot.currentPos.z == bot.idleDepotTarget.z) {
			// Adjacent to locker — wait 20-60s then reroll where to dwell
			bot.hasDepotTarget = false;
			clearDepotBlacklist(bot.guid);
			tryEmitChat(bot, player, "depot", /*channelId=*/0);
			int32_t waitSecs = uniform_random(20, 60);
			s_depotLockerRerollTime[bot.guid] = OTSYS_TIME() + waitSecs * 1000LL;
			castLog(bot, fmt::format("DEPOT: Arrived at locker, waiting {}s before reroll", waitSecs));
		} else {
			// Walk to tile adjacent to locker (maxDist=1 means stop adjacent)
			GoToDirectFirstScope directFirst; // #119: depot walk -- opt in
			if (!goTo(bot, bot.idleDepotTarget, 1)) {
				s_depotWalkRetries[bot.guid] += 2; // taken or out of reach: soon another locker
			}
		}
		return;
	}

	if (OTSYS_TIME() >= bot.dwellUntil) {
		bot.state = BotAIState::IDLE;
		bot.hasWalkTarget = false;
		bot.currentPOI = nullptr;
		bot.hasDepotTarget = false;
		bot.nextRerollTime = OTSYS_TIME() + uniform_random(3, 8) * 1000;  // short thinking pause
	}
}


// ============================================================================
// Floor change state machine (Phase 2)
// ============================================================================

void BotEngine::startFloorChange(BotState& bot, bool goDown, const Position& targetPos) {
	// Refuse to start after 5 consecutive failures — wait for reroll
	if (s_fcConsecutiveFailures[bot.guid] >= 5) {
		return;
	}
	// TRUE MULTI-FLOOR: consult the z-route planner so EVERY caller (goTo,
	// depot walks, hunt prep, PK pursuit) gets a globally planned first hop
	// instead of relying on the greedy 12-tile scan. goTo may have planned
	// already (far-portal pre-leg walk); a stale plan for another floor is
	// dropped and re-derived. No plan → legacy greedy behavior, unchanged.
	if (zGraphReady_ && targetPos.z != bot.currentPos.z) {
		auto plannedIt = s_plannedFc.find(bot.guid);
		if (plannedIt != s_plannedFc.end() && plannedIt->second.portal.pos.z != bot.currentPos.z) {
			s_plannedFc.erase(plannedIt);
			plannedIt = s_plannedFc.end();
		}
		if (plannedIt == s_plannedFc.end()) {
			ZPlannedHop hop;
			if (zPlanNextHop(bot, targetPos, hop)) {
				plannedIt = s_plannedFc.emplace(bot.guid, hop).first;
			} else if (lastZPlanGateRefused_) {
				// #344: the target is behind a level door this bot cannot pass. The greedy scan below
				// would only walk it to some floor change and into the bounce; refuse like the
				// failure guard above (fcState stays NONE, the caller gives up the walk).
				castLog(bot, fmt::format("FC: target ({},{},{}) is behind a level door for level {} -- not starting",
					targetPos.x, targetPos.y, targetPos.z, bot.cachedLevel));
				return;
			}
		}
		if (plannedIt != s_plannedFc.end()) {
			// The planned hop's direction wins — a multi-hop route may go UP
			// first even when the target floor is below (or vice versa).
			goDown = plannedIt->second.portal.goesDown;
		}
	}
	bot.fcState = FloorChangeState::SCANNING;
	bot.fcGoDown = goDown;
	bot.fcTargetPos = targetPos;
	bot.fcTransitions.clear();
	bot.fcTransIdx = 0;
	bot.fcPreZ = 0;
	bot.fcAttempts = 0;
	bot.fcStartTime = OTSYS_TIME();
}

// Called wherever the FC machine is about to abandon bot.fcTransitions[fcTransIdx] and move on to
// the next candidate. Returns true when it has already handled the give-up (caller must NOT
// advance fcTransIdx); false means "carry on with the legacy behaviour".
//
// Why this exists: the SCANNING state injects the PLANNED portal at index 0 of a
// distance-sorted list, but four separate `fcTransIdx++` sites used to walk past it on any
// difficulty and silently take a nearer, unplanned transition. The bot then changed floor in the
// wrong place and the target became unreachable — measured on a Thais NPC tour: Black Bert planned
// stairs at (32334,32206,7) but changed floor at (32350,32225,6) and gave up 15 tiles short;
// Gamel and Henricus failed the same way. The planner's entire job is choosing WHICH portal, so
// the executor must not quietly overrule it.
//
// For a bot with NO plan this is a pure no-op passthrough, so authored-waypoint navigation
// (hunts, city routes, travel) keeps the greedy list behaviour it has always had.
//
// Blacklisting on give-up is mandatory, not optional: the planner is deterministic, so dropping
// the plan without quarantining the portal would replan the SAME portal next tick and livelock.
// Once blacklisted, zPlanFullRoute's exclude lambda routes around it, and if every portal out of
// the component is blacklisted the existing s_fcConsecutiveFailures >= 5 backstop pauses FC.
bool BotEngine::fcGiveUpOnPlannedTrans(BotState& bot, const ZTransition& trans, uint8_t maxRetries,
                                       const char* site) {
	auto plannedIt = s_plannedFc.find(bot.guid);
	if (plannedIt == s_plannedFc.end() || plannedIt->second.portal.pos != trans.pos) {
		return false; // no plan, or this isn't the planned entry — legacy path
	}
	if (maxRetries > 0) {
		uint8_t& fails = s_fcPlannedApproachFails[bot.guid];
		if (++fails < maxRetries) {
			return true; // retry the SAME planned portal next tick; do not advance
		}
		s_fcPlannedApproachFails.erase(bot.guid);
	}
	// BOT_PARTY_TRAIL_FOLLOW: a party follower replaying a RESOLVED hop (curated waypoint type
	// or portal-graph match) is jammed at a portal its leader traversed seconds ago — that is
	// local congestion, not evidence of a bad portal, and s_zPortalBlacklist is engine-wide for
	// 10 minutes (poisoning it would reroute every bot on the server). Skip the quarantine for
	// those sessions ONLY. Synthetic INFERRED sessions (portalResolved == false) matched
	// nothing and have no confirmed mechanism behind them, so they keep the unconditional
	// blacklist — repeated independent failures there are exactly the signal it exists to
	// record. Anti-livelock is preserved either way: the mandatory-blacklist rule above exists
	// because the deterministic PLANNER would re-pick the same portal, but a party replay does
	// not source its portal from the planner and is capped at ZHOP_MAX_SESSION_ATTEMPTS before
	// handing off to the teleport watchdog.
	auto zhopIt = s_followerZHopSession.find(bot.guid);
	const bool partyResolvedHop = zhopIt != s_followerZHopSession.end() && zhopIt->second.portalResolved;
	if (partyResolvedHop) {
		castLog(bot, fmt::format("FC: planned portal unreachable — party replay, NOT blacklisting ({},{},{})",
			trans.pos.x, trans.pos.y, trans.pos.z));
	} else {
		castLog(bot, fmt::format("FC: planned portal unreachable — blacklisting ({},{},{})",
			trans.pos.x, trans.pos.y, trans.pos.z));
		zBlacklistPortal(trans.pos, site);
	}
	s_plannedFc.erase(bot.guid);
	s_zHopFail++;
	s_fcConsecutiveFailures[bot.guid]++;
	wpRankCursor(bot, WpRankEv::FC_FAIL); // #6
	resetFloorChange(bot);
	return true;
}

// True once the bot has come out of a teleport that stays on its floor, such as the force field in the
// palisade of the Forbidden Lands: it stands at the landing, and nearer to it than to the teleport.
static bool cameOutOfTeleport(const Position& at, const botnav::ZPortal& portal) {
	if (portal.kind != botnav::ZPortalKind::TELEPORT || portal.landing.z != portal.pos.z || at.z != portal.pos.z) {
		return false;
	}
	const auto distance = [&at](const Position& to) {
		return std::max(std::abs(static_cast<int32_t>(at.x) - static_cast<int32_t>(to.x)), std::abs(static_cast<int32_t>(at.y) - static_cast<int32_t>(to.y)));
	};
	return distance(portal.landing) <= 1 && distance(portal.landing) < distance(portal.pos);
}

void BotEngine::resetFloorChange(BotState& bot) {
	bot.fcState = FloorChangeState::NONE;
	bot.fcTransitions.clear();
	bot.fcTransIdx = 0;
	bot.fcAttempts = 0;
	s_fcBlockerRetries.erase(bot.guid);
	s_fcPlannedApproachFails.erase(bot.guid);
	s_zLegPlan.erase(bot.guid); // synthetic leg belongs to the hop being reset
	// TRUE MULTI-FLOOR: never carry a planned hop across FC sessions — the next
	// goTo/startFloorChange replans from the bot's current position (failure
	// sites blacklist the portal BEFORE resetting, so replans route around it).
	s_plannedFc.erase(bot.guid);
	s_plannedHop.erase(bot.guid);
}

// LADDER_ITEM_IDS / isLadderItemId hoisted to bot_engine_impl.hpp
// (TRUE MULTI-FLOOR: shared with the portal-graph builder in bot_zgraph.cpp).

std::shared_ptr<Item> BotEngine::findLadderItem(const Position& pos) {
	auto tile = g_game().map.getTile(pos);
	if (!tile) return nullptr;
	// Check ground item first
	if (auto ground = tile->getGround()) {
		if (ground->isLadder() || isLadderItemId(ground->getID())) return ground;
	}
	// Iterate all stacked items on tile (same pattern as Tile::getDoorItem)
	const auto* items = tile->getItemList();
	if (items) {
		for (const auto& item : *items) {
			if (item->isLadder() || isLadderItemId(item->getID())) return item;
		}
	}
	return nullptr;
}

std::shared_ptr<Item> BotEngine::findSewerItem(const Position& pos) {
	auto tile = g_game().map.getTile(pos);
	if (!tile) return nullptr;
	if (auto ground = tile->getGround()) {
		if (ground->getID() == SEWER_ITEM_ID) return ground;
	}
	const auto* items = tile->getItemList();
	if (items) {
		for (const auto& item : *items) {
			if (item->getID() == SEWER_ITEM_ID) return item;
		}
	}
	return nullptr;
}

// #298: a closed stone pile, ground (593/606/608/21341) or stacked on the floor (867 on sand) --
// the same match the z-graph's classifier and castToolAt's aim use.
// #443: plus the scripted stone pile 1822 on its own tile (botFindShovelPile).
static bool isShovelHole(const Position& pos) {
	int32_t idx = -1;
	return botFindShovelPile(g_game().map.getTile(pos), idx) != nullptr;
}

// #298: a dug pile that is now an OPEN walk-on hole (867 -> 868, floorchange down). The shovel did
// not move the bot (onUseShovel only transforms a stacked pile), so the bot steps in, like a player.
static bool isOpenedShovelHole(const Position& pos) {
	const auto tile = g_game().map.getTile(pos);
	return tile && tile->hasFlag(TILESTATE_FLOORCHANGE_DOWN) && !isShovelHole(pos);
}

static bool isRopeSpot(const Position& pos) {
	auto tile = g_game().map.getTile(pos);
	if (!tile) return false;
	auto ground = tile->getGround();
	if (ground) {
		uint16_t gid = ground->getID();
		for (auto id : ROPE_SPOT_IDS) {
			if (gid == id) return true;
		}
	}
	// Stacked rope spot items (ID 12935)
	const auto* items = tile->getItemList();
	if (items) {
		for (const auto& item : *items) {
			if (item->getID() == 12935) return true;
		}
	}
	return false;
}

bool BotEngine::tryUseLadder(BotState& bot, const Position& ladderPos, bool goDown) {
	auto player = bot.getPlayer();
	if (!player) return false;

	auto useItem = findLadderItem(ladderPos);
	if (useItem) {
		g_actions().useItem(player, ladderPos, 0, useItem, false);
		castLog(bot, fmt::format("FC: Used ladder {} at ({},{},{})",
			useItem->getID(), ladderPos.x, ladderPos.y, ladderPos.z));
		return true;
	}
	// No teleport fallback — just fail so the caller can handle it
	castLogError(bot, fmt::format("FC: No ladder item at ({},{},{}) — failed",
		ladderPos.x, ladderPos.y, ladderPos.z));
	return false;
}

void BotEngine::castLevitateSpell(BotState& bot, const Waypoint& waypoint) {
	auto player = bot.getPlayer();
	if (!player) return;

	// The direction the player must face before casting levitate. #401 round 8 / #413: extra_data comes in
	// three shapes across the tree -- "face_<dir>" (most rows), "levitate_<dir>_<up|down>" (imported
	// cloud_bot scripts: hunts 3, 31, 47) and a bare "levitate_<up|down>" (50, 52). Only the first was
	// parsed: every other row faced NORTH, the spell failed (result=2) and the FC fallback found nothing
	// (hunt 31 live: wp 28 travel_to, wp 12 travel_from, then off-floor skips and an entry teleport).
	// The row's TYPE still decides up/down; the text only gives the direction. No direction = the side
	// where levitate.lua would succeed from here (same tile tests as the spell), else north.
	bool goUp = (waypoint.type == WaypointType::LEVITATE_UP);
	std::optional<Direction> faceDir = botLevitateDirFromExtra(waypoint.extraData);
	const char* dirSource = faceDir ? "extra" : "probe";
	if (!faceDir) {
		faceDir = botLevitateProbeDir(player->getPosition(), goUp);
		if (!faceDir) {
			faceDir = DIRECTION_NORTH;
			dirSource = "default";
		}
	}
	botTurn(player, *faceDir);

	// Cast the actual levitate spell: exani hur "up" / exani hur "down" (Levitate formula).
	// #85 routes: the parameter must be quoted. Spells::playerSaySpell takes a parameter only after a
	// `"`; the unquoted "exani hur up" matches no instant spell and returns TALKACTION_CONTINUE (0), so
	// every levitate row failed (hunt 1234 Formorgar, the Farmine cauldron leg 2189, hunt 1251).
	std::string words = goUp ? "exani hur \"up\"" : "exani hur \"down\"";

	// The row waited out the cooldown (botLevitateHold): how long, for the closed loop below.
	int64_t heldMs = 0;
	if (const auto hit = s_levitateHoldSince.find(bot.guid); hit != s_levitateHoldSince.end()) {
		heldMs = OTSYS_TIME() - hit->second;
		s_levitateHoldSince.erase(hit);
		s_levitateHolds++;
	}
	const bool stillCooling = botLevitateCoolingDown(player);
	auto result = botSaySpell(player, words);
	// Closed loop: one line per cast. Threshold: result=ok on >= 95 % of the casts (a fail is a wrong
	// face_<dir>, mana, or a taken landing; result=0 again means the words no longer match the spell).
	// held = ms the row waited for the cooldown (0 = none); cooling=1 on a fail = the cooldown outlived the hold cap.
	botlog::debug("[LEVITATE] bot='{}' {} result={} face={} ({}) at=({},{},{}) wp=({},{},{}) lvl={} mana={} held={} cooling={} holds={}", bot.name,
	                goUp ? "up" : "down", result == TALKACTION_BREAK ? std::string("ok") : std::to_string(static_cast<int>(result)),
	                static_cast<int>(*faceDir), dirSource, player->getPosition().x, player->getPosition().y, player->getPosition().z, waypoint.pos.x,
	                waypoint.pos.y, waypoint.pos.z, player->getLevel(), player->getMana(), heldMs, stillCooling ? 1 : 0, s_levitateHolds);
	if (result == TALKACTION_BREAK) {
		// Spell accepted by server — show the visual speech bubble
		player->saySpell(TALKTYPE_SAY, words, false);
		castLog(bot, fmt::format("LEVITATE: Cast '{}' facing {} ({}, extra='{}') at ({},{},{})",
			words, static_cast<int>(*faceDir), dirSource, waypoint.extraData,
			waypoint.pos.x, waypoint.pos.y, waypoint.pos.z));
	} else {
		// Spell failed (cooldown, not enough mana, etc.) — fall back to FC state machine
		castLogError(bot, fmt::format("LEVITATE: Spell '{}' failed (result={}) facing {} ({}, extra='{}'), falling back to FC",
			words, static_cast<int>(result), static_cast<int>(*faceDir), dirSource, waypoint.extraData));
		bool goDown = (waypoint.type == WaypointType::LEVITATE_DOWN);
		startFloorChange(bot, goDown, waypoint.pos);
	}
}

// Parses the extra_data offset markers. `tool:<id>` / `tool:<id>@<dx>,<dy>` / `fish:<dx>,<dy>`.
bool BotEngine::parseOffsetMarker(const std::string& extra, const std::string& prefix,
                                  int32_t& dx, int32_t& dy, uint16_t& itemId) {
	dx = 0; dy = 0; itemId = 0;
	if (extra.rfind(prefix, 0) != 0) return false;
	std::string body = extra.substr(prefix.size());
	if (body.empty()) return false;

	const bool wantsItem = (prefix == "tool:");
	if (wantsItem) {
		const size_t at = body.find('@');
		const std::string idPart = (at == std::string::npos) ? body : body.substr(0, at);
		try { itemId = static_cast<uint16_t>(std::stoi(idPart)); } catch (...) { return false; }
		if (itemId == 0) return false;
		if (at == std::string::npos) return true;   // no offset: act on the waypoint's own tile
		body = body.substr(at + 1);
	}

	const size_t comma = body.find(',');
	if (comma == std::string::npos) return false;
	try {
		dx = std::stoi(body.substr(0, comma));
		dy = std::stoi(body.substr(comma + 1));
	} catch (...) { return false; }
	// Only the 8 neighbours plus the tile itself are reachable for a tool use.
	return std::abs(dx) <= 1 && std::abs(dy) <= 1;
}

// #334: the open half of every door pair in getDoorTable() (closed -> open). No id is both.
static bool botIsOpenDoorId(uint16_t id) {
	static const std::unordered_set<uint16_t> open = [] {
		std::unordered_set<uint16_t> s;
		for (const auto& [closedId, openId] : BotEngine::getDoorTable()) {
			s.insert(openId);
		}
		return s;
	}();
	return open.count(id) > 0;
}

// #334 telemetry: a route "use on tile" left an already-open door open. At most one line per 30 s, with the
// running total. Acceptance: WP_RECOVER at the Farmine levers (to=(33062,31527,z)) ~0 while [ELEVATOR] rides go on.
static void noteDoorKeptOpen(const BotState& bot, const Position& pos, uint16_t itemId) {
	static uint64_t total = 0;
	static int64_t lastLogMs = 0;
	++total;
	const int64_t now = OTSYS_TIME();
	if (now - lastLogMs < 30000) {
		return;
	}
	lastLogMs = now;
	botlog::debug("[DOOR_KEEP_OPEN] bot='{}' pos=({},{},{}) item={} hunt={} state={} total={}", bot.name, pos.x, pos.y,
		pos.z, itemId, bot.huntScriptId, botStateName(bot.state), total);
}

void BotEngine::noteObstacle(BotState& bot, const char* type, const Position& pos, const char* result,
                             uint16_t itemId) {
	const bool ok = std::strcmp(result, "ok") == 0 || std::strcmp(result, "clear") == 0
		|| std::strcmp(result, "used") == 0 || std::strcmp(result, "opened") == 0;
	if (ok) {
		s_obstacleOk++;
	} else {
		s_obstacleFail++;
	}
	botlog::debug("[OBSTACLE] bot='{}' type={} pos=({},{},{}) result={} item={} hunt={} phase={}",
		bot.name, type, pos.x, pos.y, pos.z, result, itemId, bot.huntScriptId, static_cast<int>(bot.huntPhase));
	castLog(bot, fmt::format("OBSTACLE: {} at ({},{},{}) -> {} (item {})",
		type, pos.x, pos.y, pos.z, result, itemId));
}

void BotEngine::noteShovelUse(BotState& bot, const char* site, const Position& pile, uint16_t hitId, bool used,
                              const Position& from) {
	auto player = bot.getPlayer();
	const Position at = player ? player->getPosition() : bot.currentPos;
	const char* result = "fail";
	if (at.z != from.z) {
		result = "fell";
	} else if (const auto tile = g_game().map.getTile(pile); tile && tile->hasFlag(TILESTATE_FLOORCHANGE_DOWN)) {
		result = "opened"; // a stacked pile (867) became the walk-on hole; the bot steps in next
	} else if (used) {
		result = "used";
	}
	botlog::debug("[SHOVEL] bot='{}' site={} pos=({},{},{}) id={} result={} from=({},{},{}) at=({},{},{}) hunt={} phase={}",
		bot.name, site, pile.x, pile.y, pile.z, hitId, result, from.x, from.y, from.z, at.x, at.y, at.z,
		bot.huntScriptId, static_cast<int>(bot.huntPhase));
}

bool BotEngine::useMapObjectAt(BotState& bot, uint16_t itemId, const Position& wp) {
	auto player = bot.getPlayer();
	if (!player) return false;
	// The waypoint is where the script's bot STOOD or where the object is: CloudBot scripts
	// write both (1389 stands at (32776,31146,5) and names the mechanism one tile north-west of
	// it; 1231 names the mechanism's own tile). So: the waypoint tile first, then its 8
	// neighbours, and only an object the bot can reach from where it stands -- a player has to
	// be next to a lever to pull it.
	// #271: an elevator lever is 2772 or 2773 depending on who pulled it last. Hunts 1248-1252 name
	// 2773, the map ships 2772: matching the one id only made every such use "absent".
	const std::vector<uint16_t> ids = isElevatorLeverId(itemId)
		? std::vector<uint16_t> { ELEVATOR_LEVER_READY, ELEVATOR_LEVER_USED }
		: std::vector<uint16_t> { itemId };
	std::shared_ptr<Item> best;
	Position bestPos;
	int32_t bestIdx = -1;
	int32_t bestRank = INT32_MAX;
	bool sawFar = false;
	for (int32_t dx = -1; dx <= 1; dx++) {
		for (int32_t dy = -1; dy <= 1; dy++) {
			const Position p(static_cast<uint16_t>(wp.x + dx), static_cast<uint16_t>(wp.y + dy), wp.z);
			int32_t idx = -1;
			auto item = botFindTileItem(g_game().map.getTile(p), ids, idx);
			if (!item) continue;
			if (p.z != bot.currentPos.z || !Position::areInRange<1, 1>(p, bot.currentPos)) {
				sawFar = true;
				continue;
			}
			const int32_t rank = std::abs(dx) + std::abs(dy); // the waypoint's own tile first
			if (rank < bestRank) {
				bestRank = rank;
				best = item;
				bestPos = p;
				bestIdx = idx;
			}
		}
	}
	if (!best) {
		noteObstacle(bot, "use_with", wp, sawFar ? "far" : "absent", itemId);
		return false;
	}
	const Direction dir = getDirectionTo(bot.currentPos, bestPos);
	if (bestPos != bot.currentPos && player->getDirection() != dir) {
		botTurn(player, dir);
	}
	const Position before = player->getPosition();
	const bool used = g_actions().useItem(player, bestPos, static_cast<uint8_t>(std::clamp(bestIdx, 0, 255)), best, false);
	const bool moved = player->getPosition() != before;
	// "ok" = the handler took it AND moved the bot (a gate mechanism, a wagon); "used" = it took
	// it in place (a door, a lever). A mechanism that refuses (quest storage too low) still
	// returns true -- it only sends a text message -- so for a gate "used" means "did not open".
	// #377 item 2: the move decides, not the return value. The Beregar ore wagons
	// (actions_ore_wagon.lua, aid 40023) teleport the player and then fall off the end of onUse
	// without `return true`; Actions::useItem reads that nil as "cannot use this object" and returns
	// false, so every ride of hunt 1273 logged result=fail although the bot rode the wagon.
	noteObstacle(bot, "use_with", bestPos, moved ? "ok" : (used ? "used" : "fail"), itemId);
	return used || moved;
}

// #271: the Farmine elevator (action_elevator.lua) only moves a player standing ON the platform.
// Two bots arriving together: the second used to stop one tile off (the platform was taken, or the
// waypoint recovery skipped the stand), pull from there -- the lever flipped or puffed -- and the
// route's next waypoints were a floor away, so it skip-ran to its end (Serena Ashspire, Muiredon
// Ashwhisper, 2026-11-25 14:12). A player waits for the one in front to go, steps on, and pulls
// until it moves: a lever someone just rode is "used" (2773) and needs a second pull.
// One journal line per ride: [ELEVATOR] result=rode|timeout|absent; a 5-min summary with the waits.
BotEngine::ElevatorStep BotEngine::rideElevatorLever(BotState& bot, const std::shared_ptr<Player>& player, const Waypoint& waypoint) {
	if (!player || waypoint.type != WaypointType::USE_WITH || (waypoint.itemId != 0 && !isElevatorLeverId(waypoint.itemId))) {
		return ElevatorStep::NOT_ELEVATOR;
	}
	const Position& wp = waypoint.pos;
	Position platform;
	if (!elevatorTileNear(wp, platform)) {
		return ElevatorStep::NOT_ELEVATOR;
	}
	// The lever: the elevator lever on a tile next to the platform (the row may name either).
	const std::vector<uint16_t> leverIds { ELEVATOR_LEVER_READY, ELEVATOR_LEVER_USED };
	std::shared_ptr<Item> lever;
	Position leverPos;
	int32_t leverIdx = -1;
	for (int32_t dx = -1; dx <= 1 && !lever; dx++) {
		for (int32_t dy = -1; dy <= 1 && !lever; dy++) {
			if (dx == 0 && dy == 0) {
				continue;
			}
			const Position p(static_cast<uint16_t>(platform.x + dx), static_cast<uint16_t>(platform.y + dy), platform.z);
			int32_t idx = -1;
			if (auto it = botFindTileItem(g_game().map.getTile(p), leverIds, idx)) {
				lever = it;
				leverPos = p;
				leverIdx = idx;
			}
		}
	}
	if (waypoint.itemId == 0 && (!lever || std::max(std::abs(static_cast<int32_t>(leverPos.x) - static_cast<int32_t>(wp.x)), std::abs(static_cast<int32_t>(leverPos.y) - static_cast<int32_t>(wp.y))) > 1)) {
		return ElevatorStep::NOT_ELEVATOR; // a generic "use on tile" row that is not this lever
	}
	const int64_t now = OTSYS_TIME();
	auto& r = s_elevatorRide[bot.guid];
	if (r.platform != platform || r.startMs == 0 || now - r.lastMs > 5000) {
		r = ElevatorRide {};
		r.platform = platform;
		r.startMs = now;
	}
	r.lastMs = now;
	auto finish = [&](const char* result, ElevatorStep step) {
		botlog::debug("[ELEVATOR] bot='{}' result={} platform=({},{},{}) lever=({},{},{}) uses={} waitedMs={} walks={} ms={} pos=({},{},{}) state={} route={}",
			bot.name, result, platform.x, platform.y, platform.z, leverPos.x, leverPos.y, leverPos.z, r.uses,
			r.waitTicks > 0 && r.waitSinceMs > 0 ? now - r.waitSinceMs : 0, r.walkTries, now - r.startMs,
			bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, botStateName(bot.state), bot.huntScriptId);
		s_elevatorRide.erase(bot.guid);
		return step;
	};
	if (!lever) {
		s_elev5mAbsent++;
		return finish("absent", ElevatorStep::FAILED);
	}
	if (bot.currentPos.z != platform.z) {
		return finish("offfloor", ElevatorStep::FAILED);
	}
	if (now - r.startMs > ELEVATOR_RIDE_MS) {
		s_elev5mTimeouts++;
		return finish("timeout", ElevatorStep::FAILED);
	}
	if (bot.currentPos != platform) {
		// Taken: whoever stands there is about to go (or will be gone by the budget). Wait beside it.
		const auto ptile = g_game().map.getTile(platform);
		const auto cs = ptile ? ptile->getCreatures() : nullptr;
		bool taken = false;
		if (cs) {
			for (const auto& c : *cs) {
				if (c && c != player && !c->isInGhostMode()) {
					taken = true;
					break;
				}
			}
		}
		if (taken) {
			if (r.waitTicks++ == 0) {
				r.waitSinceMs = now;
				s_elev5mWaits++;
				castLog(bot, fmt::format("ELEVATOR: platform ({},{},{}) taken -- waiting", platform.x, platform.y, platform.z));
			}
			return ElevatorStep::PENDING;
		}
		if (player->listWalkDir.empty()) {
			r.walkTries++;
			s_elev5mWalks++;
			if (Position::areInRange<1, 1>(bot.currentPos, platform)) {
				botStartAutoWalk(bot, player, { getDirectionTo(bot.currentPos, platform) }); // one step on
			} else {
				goTo(bot, platform, 0);
			}
		}
		return ElevatorStep::PENDING;
	}
	if (!player->listWalkDir.empty()) {
		player->listWalkDir.clear();
		player->stopEventWalk();
	}
	if (now < r.nextUseMs) {
		return ElevatorStep::PENDING;
	}
	const Direction dir = getDirectionTo(bot.currentPos, leverPos);
	if (player->getDirection() != dir) {
		botTurn(player, dir);
	}
	const uint16_t was = lever->getID();
	const Position before = player->getPosition();
	g_actions().useItem(player, leverPos, static_cast<uint8_t>(std::clamp(leverIdx, 0, 255)), lever, false);
	r.uses++;
	if (player->getPosition() != before) {
		bot.currentPos = player->getPosition();
		s_elev5mRides++;
		return finish("rode", ElevatorStep::RODE);
	}
	if (was == ELEVATOR_LEVER_USED) {
		s_elev5mFlips++; // a "used" lever: this pull only reset it -- the next one rides
	}
	if (r.uses >= ELEVATOR_MAX_USES) {
		return finish("stuck", ElevatorStep::FAILED);
	}
	r.nextUseMs = now + uniform_random(600, 1000);
	return ElevatorStep::PENDING;
}

bool BotEngine::handleActionWaypoint(BotState& bot, const Waypoint& waypoint) {
	auto player = bot.getPlayer();
	if (!player) return false;

	auto& wp = waypoint.pos;

	// ---- extra_data markers, readable on ANY waypoint type ----
	// The PREFIX ALONE decides the return value, never the parse result: a malformed marker must
	// still make the caller take the action pause. Returning false there would drop the waypoint
	// into the NODE/STAND `continue` path in followWaypoints, which navigates to the next
	// waypoint on the same tick — the exact bug the pause exists to prevent.
	{
		const bool isFish = waypoint.extraData.rfind("fish:", 0) == 0;
		const bool isTool = waypoint.extraData.rfind("tool:", 0) == 0;
		if (isFish || isTool) {
			int32_t dx = 0, dy = 0;
			uint16_t toolId = 0;
			if (!parseOffsetMarker(waypoint.extraData, isFish ? "fish:" : "tool:", dx, dy, toolId)) {
				castLogError(bot, fmt::format("ACTION: malformed marker '{}' at ({},{},{})",
					waypoint.extraData, wp.x, wp.y, wp.z));
				return true; // fail safe, not fail open
			}
			const Position target(static_cast<uint16_t>(wp.x + dx),
			                      static_cast<uint16_t>(wp.y + dy), wp.z);
			if (isFish) {
				beginIceFishSession(bot, target);
			} else if (castToolAt(bot, toolId, target)) {
				castLog(bot, fmt::format("ACTION: Used tool {} at ({},{},{})",
					toolId, target.x, target.y, target.z));
			}
			return true;
		}
		// #430: `pretend_delay` (the importer's mark for a cfg supply stop: bank, sell, buy_*, check_*,
		// npc_refill -- the bot "does" it by standing there). Never ported from the Lua follower, so the
		// marker was parsed and ignored: hunt 71's LEAVING left the trainer-room stand (wp 40) on the tick it
		// arrived. Stand there 3-10 s, the NPC_INTERACT dwell, through the caller's action-pause gate.
		if (waypoint.extraData == "pretend_delay") {
			const int32_t waitMs = uniform_random(3000, 10000);
			auto& pauseUntil = s_actionWpPauseUntil[bot.guid];
			pauseUntil = std::max(pauseUntil, OTSYS_TIME() + waitMs);
			static const Direction kPretendDirs[4] = { DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST };
			botTurn(player, kPretendDirs[uniform_random(0, 3)]);
			s_wpPretendTotal++;
			s_wpPretendMs += static_cast<uint64_t>(waitMs);
			castLog(bot, fmt::format("ACTION: pretend_delay at ({},{},{}), standing {}ms", wp.x, wp.y, wp.z, waitMs));
			const int64_t nowMs = OTSYS_TIME();
			if (nowMs - s_wpPretendLogMs >= 30000) {
				s_wpPretendLogMs = nowMs;
				botlog::debug("[WP_PRETEND] bot='{}' state={} at=({},{},{}) pause={}ms total={} avgMs={}", bot.name,
					botStateName(bot.state), wp.x, wp.y, wp.z, waitMs, s_wpPretendTotal, s_wpPretendMs / s_wpPretendTotal);
			}
			return true;
		}
	}

	if (waypoint.type == WaypointType::MACHETE) {
		// #288: through castToolAt, which aims at the grass ITEM. The old stackpos 0 handed
		// onUseMachete the jungle floor under it, so nothing was ever cut: the bot then walked
		// into a dead-end pocket beside the grass, sat out the 30s stuck timer and was
		// entry-teleported (1207, (32823,32091,7)).
		int32_t grassIdx = -1;
		if (!botFindTileItem(g_game().map.getTile(wp), MACHETE_TARGET_IDS, grassIdx)) {
			noteObstacle(bot, "machete", wp, "clear"); // already cut (someone passed), nothing to do
		} else {
			uint16_t hit = 0;
			const bool used = castToolAt(bot, MACHETE_ITEM_ID, wp, &hit);
			int32_t stillIdx = -1;
			const bool cut = used && !botFindTileItem(g_game().map.getTile(wp), MACHETE_TARGET_IDS, stillIdx);
			noteObstacle(bot, "machete", wp, cut ? "ok" : "fail", hit);
		}
	} else if (waypoint.type == WaypointType::USE_WITH && waypoint.itemId > 0
	           && !Item::items[waypoint.itemId].pickupable) {
		// #288: the item is a MAP OBJECT (Yalahar gate mechanism, lever, door, ore wagon), not
		// a tool. The old path conjured a fresh copy of it and "used" that on the tile -- a
		// copy has no uid/aid, so no action fired and the gate never opened (1389/1274/1276).
		useMapObjectAt(bot, waypoint.itemId, wp);
	} else if (waypoint.type == WaypointType::USE_WITH && waypoint.itemId > 0) {
		// A tool (pickupable): a temp copy used on the tile, as before -- now through castToolAt, so
		// a shovel (the z-planner's SHOVEL_HOLE legs, quest rows) or a machete aims at the pile /
		// grass item and not at the ground under it (#288). Any other tool keeps the ground index.
		uint16_t hit = 0;
		const Position from = player->getPosition();
		const bool used = castToolAt(bot, waypoint.itemId, wp, &hit);
		if (waypoint.itemId == SHOVEL_ITEM_ID) {
			noteShovelUse(bot, "use_with", wp, hit, used, from); // #443
		}
		if (waypoint.itemId == SHOVEL_ITEM_ID || waypoint.itemId == MACHETE_ITEM_ID) {
			noteObstacle(bot, waypoint.itemId == SHOVEL_ITEM_ID ? "use_with_shovel" : "use_with_machete", wp,
				used ? "used" : "fail", hit);
		}
		castLog(bot, fmt::format("ACTION: Used item {} at ({},{},{})", waypoint.itemId, wp.x, wp.y, wp.z));
	} else if (waypoint.type == WaypointType::USE_WITH && waypoint.itemId == 0) {
		// "use on tile" — use an item at the target position (levers, switches, etc.)
		auto tile = g_game().map.getTile(wp);
		if (tile) {
			// Explicit-target form: extra_data "tile_item:ID[,ID...]" — use the tile's
			// ground/stacked item whose id is in the set. Needed for harvest nodes like
			// Oramond juicy roots (21104,21105) whose Action is registered by item id, so
			// they carry no actionId/forceUse to detect generically. Surgical: only
			// waypoints carrying this prefix take this path; the generic path below is
			// untouched.
			static const std::string kTileItemPrefix = "tile_item:";
			if (waypoint.extraData.rfind(kTileItemPrefix, 0) == 0) {
				std::unordered_set<uint16_t> targetIds;
				const std::string ids = waypoint.extraData.substr(kTileItemPrefix.size());
				size_t start = 0;
				while (start <= ids.size()) {
					size_t comma = ids.find(',', start);
					std::string tok = ids.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
					try {
						if (!tok.empty()) targetIds.insert(static_cast<uint16_t>(std::stoi(tok)));
					} catch (...) { }
					if (comma == std::string::npos) break;
					start = comma + 1;
				}
				std::shared_ptr<Item> useItem = nullptr;
				// Ground first (harvest nodes are typically ground-layer), then stacked.
				if (auto ground = tile->getGround(); ground && targetIds.count(ground->getID()) > 0) {
					useItem = ground;
				}
				if (!useItem) {
					if (auto items = tile->getItemList()) {
						for (const auto& item : *items) {
							if (targetIds.count(item->getID()) > 0) { useItem = item; break; }
						}
					}
				}
				if (useItem) {
					g_actions().useItem(player, wp, 0, useItem, false);
					castLog(bot, fmt::format("ACTION: Used tile item {} at ({},{},{})", useItem->getID(), wp.x, wp.y, wp.z));
				} else {
					castLog(bot, fmt::format("ACTION: No target tile item found at ({},{},{})", wp.x, wp.y, wp.z));
				}
			} else {
				// Generic "use on tile" — prefer items with actionId (levers, quest items)
				// over furniture/decoration.
				std::shared_ptr<Item> useItem = nullptr;
				std::shared_ptr<Item> actionIdItem = nullptr;
				if (auto items = tile->getItemList()) {
					for (const auto& item : *items) {
						if (item->getID() < 100) continue;
						// #76: never "use" litter lying on the tile. The route means a map object
						// (lever, door, ladder); a pickupable item with no action id is something
						// dropped there -- typically the empty flasks bots drop (maybeDropFlasks) --
						// and a plain use of an empty flask ran cask_and_kegs.lua with no target.
						if (item->isPickupable() && item->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID) == 0) {
							continue;
						}
						if (!useItem) useItem = item;
						if (item->getAttribute<uint16_t>(ItemAttribute_t::ACTIONID) > 0 && !actionIdItem) actionIdItem = item;
					}
				}
				if (actionIdItem) useItem = actionIdItem;
				// #334: "use on tile" on a door toggles it, and imported scripts use a door tile twice (the
				// Farmine elevator gates: 33061,31529 z10/z12/z14 in town_12.csv and hunts 1277/1280/2068/
				// 2078/2079). The second use shut the door the first had opened, the walk to the lever then
				// failed at the shut door, and WP_RECOVER fired on every ride. A route only ever wants a door
				// open, so an open door is left as it is (a closed one still opens through the use below).
				if (useItem && botIsOpenDoorId(useItem->getID())) {
					noteDoorKeptOpen(bot, wp, useItem->getID());
				} else if (useItem) {
					g_actions().useItem(player, wp, 0, useItem, false);
					castLog(bot, fmt::format("ACTION: Used tile item {} at ({},{},{})", useItem->getID(), wp.x, wp.y, wp.z));
				} else {
					castLog(bot, fmt::format("ACTION: No useable item found at ({},{},{})", wp.x, wp.y, wp.z));
				}
			}
		}
	} else if (waypoint.type == WaypointType::LADDER) {
		// Use findLadderItem to find the actual ladder by known item IDs
		auto useItem = findLadderItem(wp);
		if (useItem) {
			g_actions().useItem(player, wp, 0, useItem, false);
			castLog(bot, fmt::format("ACTION: Used ladder item {} at ({},{},{})", useItem->getID(), wp.x, wp.y, wp.z));
		} else {
			castLog(bot, fmt::format("ACTION: No ladder found at ({},{},{})", wp.x, wp.y, wp.z));
		}
	} else if (waypoint.type == WaypointType::ROPE) {
		// Use rope item (like use_with, but with the rope item id) — pulls bot UP through hole
		auto tempRope = Item::CreateItem(ROPE_ITEM_ID, 1);
		if (tempRope) {
			g_actions().useItemEx(player, bot.currentPos, wp, 0, tempRope, false);
			castLog(bot, fmt::format("ACTION: Used rope at ({},{},{})", wp.x, wp.y, wp.z));
		}
	} else if (waypoint.type == WaypointType::DOOR) {
		tryOpenDoorAt(bot, player, wp);
		castLog(bot, fmt::format("ACTION: Opened door at ({},{},{})", wp.x, wp.y, wp.z));
	} else if (waypoint.type == WaypointType::NPC_INTERACT) {
		// Greet, then stand there like a player reading the NPC's reply. Same 3-10s dwell the
		// boat/carpet captains use (bot_travel.cpp), so an NPC stop reads the same way whether the
		// route is a quest walkthrough or a ferry ride.
		//
		// The hold is what makes this waypoint type a stop rather than a drive-by; followWaypoints
		// merges it with its own 500ms action pause via std::max, so ordering between the two is
		// not load-bearing here.
		const char* greeting = (uniform_random(0, 1) == 0) ? "hi" : "hello";
		botMoveFaceNpc(bot, player); // #198
		botSayLocal(player, greeting);
		const int32_t waitMs = uniform_random(3, 10) * 1000;
		auto& pauseUntil = s_actionWpPauseUntil[bot.guid];
		pauseUntil = std::max(pauseUntil, OTSYS_TIME() + waitMs);
		castLog(bot, fmt::format("ACTION: Said '{}' at NPC waypoint ({},{},{}), waiting {}s",
			greeting, wp.x, wp.y, wp.z, waitMs / 1000));
		return true;
	}
	// No marker fired. Every branch above is a non-NODE/STAND waypoint type, so the caller's
	// `didAction || type != NODE && type != STAND` gate is already true for them via the right
	// operand — this return only matters for the marker case handled at the top.
	return false;
}

std::vector<ZTransition> BotEngine::findZTransitions(const Position& center, int32_t radius, bool goDown) {
	std::vector<ZTransition> results;

	for (int32_t dx = -radius; dx <= radius; dx++) {
		for (int32_t dy = -radius; dy <= radius; dy++) {
			Position checkPos(center.x + dx, center.y + dy, center.z);
			auto tile = g_game().map.getTile(checkPos);
			if (!tile) continue;

			int32_t d = std::abs(dx) + std::abs(dy);

			if (goDown && tile->hasFlag(TILESTATE_FLOORCHANGE_DOWN)) {
				results.push_back({checkPos, "stairs", d});
			} else if (!goDown) {
				if (tile->hasFlag(TILESTATE_FLOORCHANGE) && !tile->hasFlag(TILESTATE_FLOORCHANGE_DOWN)) {
					// Standard UP transitions (stairs with NORTH/SOUTH/EAST/WEST floorchange)
					results.push_back({checkPos, "stairs", d});
				} else if (findLadderItem(checkPos)) {
					// Ladder item found — can USE to go UP (works with or without FLOORCHANGE_DOWN)
					results.push_back({checkPos, "ladder", d});
				}
			}

			// Item scan: sewer grates (going DOWN) are USE items without tile flags
			if (goDown && !tile->hasFlag(TILESTATE_FLOORCHANGE_DOWN)) {
				if (findSewerItem(checkPos)) {
					results.push_back({checkPos, "sewer", d});
				}
			}

			// Shovel holes (going DOWN) — stone piles without FLOORCHANGE flags
			if (goDown && !tile->hasFlag(TILESTATE_FLOORCHANGE_DOWN)) {
				if (isShovelHole(checkPos)) {
					results.push_back({checkPos, "shovel", d});
				}
			}

			// Rope spots (going UP) — underground holes without FLOORCHANGE flags
			if (!goDown) {
				if (isRopeSpot(checkPos)) {
					results.push_back({checkPos, "rope", d});
				}
			}
		}
	}

	// Sort by distance
	std::sort(results.begin(), results.end(), [](const ZTransition& a, const ZTransition& b) {
		return a.dist < b.dist;
	});

	return results;
}

Position BotEngine::computeFloorChangeDest(const Position& fcPos, bool goDown) {
	int32_t destX = fcPos.x, destY = fcPos.y;
	uint8_t destZ = goDown ? fcPos.z + 1 : fcPos.z - 1;

	if (goDown) {
		auto belowTile = g_game().map.getTile(Position(fcPos.x, fcPos.y, fcPos.z + 1));
		if (belowTile) {
			if (belowTile->hasFlag(TILESTATE_FLOORCHANGE_NORTH)) destY++;
			if (belowTile->hasFlag(TILESTATE_FLOORCHANGE_SOUTH)) destY--;
			if (belowTile->hasFlag(TILESTATE_FLOORCHANGE_SOUTH_ALT)) destY -= 2;
			if (belowTile->hasFlag(TILESTATE_FLOORCHANGE_EAST)) destX--;
			if (belowTile->hasFlag(TILESTATE_FLOORCHANGE_EAST_ALT)) destX -= 2;
			if (belowTile->hasFlag(TILESTATE_FLOORCHANGE_WEST)) destX++;
		}
	} else {
		auto tile = g_game().map.getTile(fcPos);
		if (tile) {
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_NORTH)) destY--;
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_SOUTH)) destY++;
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_SOUTH_ALT)) destY += 2;
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_EAST)) destX++;
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_EAST_ALT)) destX += 2;
			if (tile->hasFlag(TILESTATE_FLOORCHANGE_WEST)) destX--;
		}
	}

	return Position(destX, destY, destZ);
}

void BotEngine::handleFloorChange(BotState& bot) {
	BotCostScope costScope(BCB_FC); // #395
	auto player = bot.getPlayer();
	if (!player) { resetFloorChange(bot); return; }

	// Timeout. Planned hops (TRUE MULTI-FLOOR) get a larger budget: their
	// WALKING_TO leg may legitimately span up to Z_LEG_MAX tiles, which does
	// not fit in the legacy 15s. On expiry the planned portal is quarantined
	// so the next plan routes around it.
	{
		auto plannedIt = s_plannedFc.find(bot.guid);
		const int64_t budgetMs = (plannedIt != s_plannedFc.end()) ? 60 * 1000 : FC_TIMEOUT * 1000;
		if (OTSYS_TIME() - bot.fcStartTime > budgetMs) {
			if (plannedIt != s_plannedFc.end()) {
				// A 60s no-progress budget expiring is usually TRANSIENT (a creature parked on the
				// leg, a slow door, momentary tile contention) — not proof the portal is bad. Give
				// it the same 3-attempt allowance the approach failure path uses before quarantining,
				// otherwise one unlucky tick deletes the only route between two areas for 10 minutes.
				const ZTransition trans { plannedIt->second.portal.pos, "timeout", 0 };
				if (fcGiveUpOnPlannedTrans(bot, trans, 3, "timeout")) {
					bot.fcStartTime = OTSYS_TIME(); // retry branch: restart the budget, keep the plan
					return;
				}
				s_zHopFail++;
			}
			s_fcConsecutiveFailures[bot.guid]++;
			wpRankCursor(bot, WpRankEv::FC_FAIL); // #6
			resetFloorChange(bot);
			return;
		}
	}

	switch (bot.fcState) {
		case FloorChangeState::SCANNING: {
			auto transitions = findZTransitions(bot.currentPos, FC_SCAN_RADIUS, bot.fcGoDown);

			// Search around where target was last seen on our z-level (most accurate for finding
			// the transition they actually used, since target has already changed floors)
			auto lastSameZIt = s_targetLastSameZPos.find(bot.guid);
			if (lastSameZIt != s_targetLastSameZPos.end()) {
				auto lastZTrans = findZTransitions(
					Position(lastSameZIt->second.x, lastSameZIt->second.y, bot.currentPos.z),
					FC_SCAN_RADIUS, bot.fcGoDown);
				for (auto& t : lastZTrans) {
					bool found = false;
					for (const auto& existing : transitions) {
						if (existing.pos == t.pos) { found = true; break; }
					}
					if (!found) transitions.push_back(std::move(t));
				}
			}

			// Also search around target's current projected position
			if (bot.fcTargetPos.x > 0) {
				auto targetTrans = findZTransitions(
					Position(bot.fcTargetPos.x, bot.fcTargetPos.y, bot.currentPos.z),
					FC_SCAN_RADIUS, bot.fcGoDown);
				for (auto& t : targetTrans) {
					// Dedup and add
					bool found = false;
					for (const auto& existing : transitions) {
						if (existing.pos == t.pos) { found = true; break; }
					}
					if (!found) transitions.push_back(std::move(t));
				}
			}

			// Sort by distance from bot
			std::sort(transitions.begin(), transitions.end(), [&](const ZTransition& a, const ZTransition& b) {
				int32_t da = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(a.pos.x)) +
							std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(a.pos.y));
				int32_t db = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(b.pos.x)) +
							std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(b.pos.y));
				return da < db;
			});

			// TRUE MULTI-FLOOR: the globally planned hop goes FIRST — the greedy
			// nearest-transition order stays behind it as fallback. This also
			// rescues the "no transitions within 12 tiles" case: the planned
			// portal is injected even when the local scan found nothing.
			{
				auto plannedIt = s_plannedFc.find(bot.guid);
				if (plannedIt != s_plannedFc.end() && plannedIt->second.portal.pos.z == bot.currentPos.z) {
					const auto& hop = plannedIt->second.portal;
					const char* machineType = "stairs"; // walk-on default (stairs/holes/teleports)
					switch (hop.kind) {
						case botnav::ZPortalKind::LADDER:
							machineType = "ladder";
							break;
						case botnav::ZPortalKind::ROPE_SPOT:
							machineType = "rope";
							break;
						case botnav::ZPortalKind::SEWER:
							machineType = "sewer";
							break;
						case botnav::ZPortalKind::SHOVEL_HOLE:
							machineType = "shovel";
							break;
						default:
							break;
					}
					std::erase_if(transitions, [&](const ZTransition& t) { return t.pos == hop.pos; });
					transitions.insert(transitions.begin(), ZTransition { hop.pos, machineType, 0 });
					castLog(bot, fmt::format("FC_SCAN: planned hop injected first — {} at ({},{},{})",
						machineType, hop.pos.x, hop.pos.y, hop.pos.z));
				}
			}

			// Debug: log all found transitions
			{
				std::string searchCenters = fmt::format("bot=({},{},{})", bot.currentPos.x, bot.currentPos.y, bot.currentPos.z);
				if (lastSameZIt != s_targetLastSameZPos.end()) {
					searchCenters += fmt::format(" lastSameZ=({},{},{})", lastSameZIt->second.x, lastSameZIt->second.y, lastSameZIt->second.z);
				}
				if (bot.fcTargetPos.x > 0) {
					searchCenters += fmt::format(" target=({},{},{})", bot.fcTargetPos.x, bot.fcTargetPos.y, bot.fcTargetPos.z);
				}
				castLog(bot, fmt::format("FC_SCAN: {} {} — found {} transitions, centers: {}",
					bot.fcGoDown ? "DOWN" : "UP", fmt::format("radius={}", FC_SCAN_RADIUS),
					transitions.size(), searchCenters));
				for (size_t i = 0; i < transitions.size() && i < 5; i++) {
					auto& t = transitions[i];
					int32_t d = std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(t.pos.x)) +
						std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(t.pos.y));
					castLog(bot, fmt::format("  FC_TRANS[{}]: type={} pos=({},{},{}) botDist={}",
						i, t.type, t.pos.x, t.pos.y, t.pos.z, d));
				}
			}

			if (transitions.empty()) {
				s_fcConsecutiveFailures[bot.guid]++;
				wpRankCursor(bot, WpRankEv::FC_FAIL); // #6
				if (s_fcConsecutiveFailures[bot.guid] >= 5) {
					castLog(bot, "FC_SCAN: 5 consecutive failures, pausing FC until reroll");
				} else {
					castLog(bot, "FC_SCAN: No transitions found — resetting");
				}
				resetFloorChange(bot);
				return;
			}

			bot.fcTransitions = std::move(transitions);
			bot.fcTransIdx = 0;
			bot.fcState = FloorChangeState::WALKING_TO;
			castLog(bot, fmt::format("FC_SCAN: Selected {} transitions, moving to WALKING_TO",
				bot.fcTransitions.size()));
			break;
		}

		case FloorChangeState::WALKING_TO: {
			// #213: a floor change that happens DURING the approach walk. The walk queue is built
			// on the source floor with FC tiles excluded, but a step that fails or is pushed leaves
			// the rest of the queue one tile off its line (#144), and one such step can land on a
			// DIFFERENT stair. The #144 detector calls that a Jump and leaves it to this machine.
			// The leftover directions then cannot drain on the new floor, so the old
			// `listWalkDir non-empty -> return` guard below parked the bot here for good (live:
			// fc=2, pathLen=22, 9+ minutes on (32360,32243,6)). So: check the floor FIRST, drop
			// the stale queue, and let VERIFYING judge what was traversed.
			{
				uint8_t sourceZ = bot.currentPos.z;
				if (auto pIt = s_plannedFc.find(bot.guid); pIt != s_plannedFc.end()) {
					sourceZ = pIt->second.portal.pos.z;
				} else if (bot.fcTransIdx < bot.fcTransitions.size()) {
					sourceZ = bot.fcTransitions[bot.fcTransIdx].pos.z;
				}
				if (bot.currentPos.z != sourceZ) {
					if (!player->listWalkDir.empty()) {
						player->listWalkDir.clear();
						player->stopEventWalk();
					}
					s_zLegPlan.erase(bot.guid);
					s_routeWpTimer.erase(bot.guid);
					s_routeProgress.erase(bot.guid);
					bot.fcPreZ = sourceZ;
					bot.fcState = FloorChangeState::VERIFYING;
					return;
				}
			}
			if (!player->listWalkDir.empty()) return;

			// PLANNED HOP: walk it as ordinary waypoints (doors + the portal action) through the
			// same followWaypoints machinery that walks authored routes, instead of the greedy
			// transition scan below. This is what gives multi-floor hops door handling — the
			// legacy path has none beyond a 1-3 tile peek, which is why bots stalled on the Thais
			// castle doors 7-15 tiles out.
			{
				auto plannedIt = s_plannedFc.find(bot.guid);
				if (plannedIt != s_plannedFc.end()) {
					const auto& hop = plannedIt->second.portal;

					// Did the transition already happen? Either a USE action fired last tick and
					// this tick's position sync just picked it up, or the bot auto-walked onto a
					// walk-on FC tile (the server changes z on step-in; we only see it after).
					// This MUST be checked before re-entering followWaypoints: its own walk-on-FC
					// arrival test requires currentPos.z to already differ, so calling it again
					// here would never match and we would fall through to the legacy scan on the
					// wrong floor. VERIFYING is the only place success is judged.
					if (bot.currentPos.z != hop.pos.z || cameOutOfTeleport(bot.currentPos, hop)) {
						bot.fcPreZ = hop.pos.z;
						// The leg is done: close it AND its clocks (#118). Erasing only the leg
						// left s_routeWpTimer/s_routeProgress behind, and the next route at the
						// same waypoint index inherited them as an instant "stuck" skip.
						s_zLegPlan.erase(bot.guid);
						s_routeWpTimer.erase(bot.guid);
						s_routeProgress.erase(bot.guid);
						bot.fcState = FloorChangeState::VERIFYING;
						return;
					}

					bot.fcPreZ = bot.currentPos.z; // stamped while still on the source floor
					auto& leg = ensureZLegPlan(bot, bot.currentPos, hop);
					if (leg.gateRefused) {
						// #344: the hop is behind a level door for this bot. No global quarantine (another
						// bot may pass it) and no retry ladder: ensureZLegPlan recorded the per-bot
						// exclusion, so drop the hop and let the walk replan without it.
						s_zLegPlan.erase(bot.guid);
						s_plannedFc.erase(plannedIt);
						s_zHopFail++;
						resetFloorChange(bot);
						return;
					}
					WaypointFollowConfig cfg;
					cfg.logPrefix = "ZLEG";
					cfg.globalTimeoutMs = 60000;
					cfg.perWpStuckMs = 15000;
					// Measure the 15 s as time WITHOUT getting closer, like planScopedWalk's approach
					// config does (#117). This is the same leg (ensureZLegPlan reuses it), and its
					// clock was last stamped when the approach path was queued: neither doIdle nor
					// this state calls followWaypoints while a walk is queued. A long queued approach
					// (baseline B5: a 73-step detour to a stair 13 tiles away) therefore arrived here
					// with 27 s already on the clock and skipped the portal on the first call --
					// a false `pathout stuck reason=wp-skip-timeout val=27406`, and since #42 a
					// spurious strike toward the 3-strike portal quarantine. With progress tracking
					// the drain tick sees the bot closer than the best distance and re-arms the clock;
					// a bot that genuinely stops moving still times out after 15 s.
					cfg.trackMovementProgress = true;
					cfg.zChangeGraceMs = 500;
					// A planned-hop leg is a planner leg (#130), the same leg planScopedWalk's ZLEG
					// walks while the portal is still far: escalate a failed waypoint walk to ONE
					// bounded wide search (goToWide: 4096 nodes, PATH_WIDE_DIST, 1 per bot per 15 s,
					// only after the 512-node chunked goTo failed). Without it the chunk walker's
					// straight-line target dead-ends against a dogleg the planner already priced as
					// walkable -- B5 G3: (32390,32223,7) -> stairs (32350,32246,7) is a 91-tile route
					// south around the block; every chunk search failed for 3 x 15 s, the stair was
					// quarantined and the greedy fallback climbed a ladder into a z6 pocket. Offline
					// (botnavsim widecheck, legs the planner's LocalReach gate accepts, to walk-on portals): z7
					// 105/400 chunk dead ends -> 0, z6 13 -> 0, z8 14 -> 0, no walk lost or changed.
					// Not goTo's per-tick path, but NOT a rare caller either: every cross-floor goTo
					// whose z-plan landed walks this leg. So the cost is bounded by goToWide itself:
					// one search per bot per 15 s after a miss (2 s after a hit) and at most 2 per
					// tick across all bots, the rest deferred. Live cost: "[WIDE] 60s".
					cfg.wideSearchOnFail = true;
					cfg.stepOntoTeleports = false;
					// A leg to a teleport ends next to it, and the step onto it is still to come.
					const bool stepNext = hop.kind == botnav::ZPortalKind::TELEPORT && bot.fcTransIdx < bot.fcTransitions.size()
						&& bot.fcTransitions[bot.fcTransIdx].pos == hop.pos;
					auto res = followWaypoints(bot, leg.wps, leg.idx, leg.skipCount, cfg);
					if (leg.idx >= leg.wps.size()
					    && (leg.wps.empty() || !res.lastReachedIndex || *res.lastReachedIndex != leg.wps.size() - 1)) {
						// A timeout/path skip consumes the cursor too; it did not execute
						// the terminal portal. Use the bounded approach-failure path.
						res.aborted = true;
					}
					if (res.aborted) {
						// An aborted leg is usually transient — the 60s budget is keyed on waypoint
						// PROGRESS, so a compound obstruction (e.g. a second door the one-shot
						// zFindDoorsOnPath never saw) can burn it while the bot is still doing
						// legitimate work. Allow 3 attempts before quarantining; on the retry branch
						// drop the leg plan only, keeping s_plannedFc so the next tick rebuilds the
						// leg fresh via ensureZLegPlan and retries the SAME planned hop.
						const ZTransition trans { hop.pos, "zleg", 0 };
						s_zLegPlan.erase(bot.guid);
						if (fcGiveUpOnPlannedTrans(bot, trans, 3, "zleg")) {
							// `trans`, NOT `hop`: hop is a reference INTO s_plannedFc
							// (const auto& hop = plannedIt->second.portal above), and the give-up
							// branch of fcGiveUpOnPlannedTrans erases that entry — reading hop here
							// is a use-after-free. It crashed the server with SIGSEGV once.
							castLog(bot, fmt::format("ZLEG: leg aborted at ({},{},{})",
								trans.pos.x, trans.pos.y, trans.pos.z));
							// The helper retains retry state or performs the final reset.
							// Resetting here would erase its counter on the first retry.
							// Restart the 60s FC budget like the timeout branch does: without the
							// resetFloorChange this branch used to run, the budget kept running across
							// retries, and its expiry charged a further strike to the same counter, so
							// a transient blocker could quarantine the portal after ~75s.
							bot.fcStartTime = OTSYS_TIME();
							return;
						}
						zBlacklistPortal(hop.pos, "zleg");
						s_plannedFc.erase(plannedIt);
						s_zHopFail++;
						resetFloorChange(bot);
						return;
					}
					// Terminal waypoint consumed this tick (the USE action fired). Hand off
					// immediately rather than waiting for a later call to report !inProgress —
					// followWaypoints returns early on the action tick with inProgress still true.
					if (leg.idx >= leg.wps.size()) {
						s_zLegPlan.erase(bot.guid);
						s_routeWpTimer.erase(bot.guid); // leg closed with its clocks (#118)
						s_routeProgress.erase(bot.guid);
						bot.fcState = stepNext ? FloorChangeState::STEPPING_ON : FloorChangeState::VERIFYING;
					}
					return;
				}
			}

			if (bot.fcTransIdx >= bot.fcTransitions.size()) {
				s_fcConsecutiveFailures[bot.guid]++;
				wpRankCursor(bot, WpRankEv::FC_FAIL); // #6
				if (s_fcConsecutiveFailures[bot.guid] >= 5) {
					castLog(bot, "FC_WALK: 5 consecutive failures (all transitions exhausted), pausing FC until reroll");
				}
				resetFloorChange(bot);
				return;
			}

			auto& trans = bot.fcTransitions[bot.fcTransIdx];
			int32_t dist = std::max(
				std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(trans.pos.x)),
				std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(trans.pos.y)));

			// Skip transitions that are too far for A* to reach — EXCEPT the
			// planned hop, which is walked with the chunked goTo (TRUE
			// MULTI-FLOOR: legs up to Z_LEG_MAX are legitimate; goTo's
			// CHUNK_DIST sub-pathing keeps each A* inside its node budget).
			if (dist > PATH_MAX_DIST) {
				auto plannedIt = s_plannedFc.find(bot.guid);
				if (plannedIt != s_plannedFc.end() && plannedIt->second.portal.pos == trans.pos) {
					Position legTarget(trans.pos.x, trans.pos.y, bot.currentPos.z);
					if (goTo(bot, legTarget, 1)) {
						s_zLegWalks++;
						return; // walking the leg; re-evaluate next tick
					}
					// Leg unwalkable — drop the plan, quarantine the portal.
					zBlacklistPortal(trans.pos, "legacy_farleg");
					s_plannedFc.erase(bot.guid);
					s_zHopFail++;
				}
				bot.fcTransIdx++;
				if (bot.fcTransIdx >= bot.fcTransitions.size()) {
					s_fcConsecutiveFailures[bot.guid]++;
					wpRankCursor(bot, WpRankEv::FC_FAIL); // #6
					resetFloorChange(bot);
				}
				return;
			}

			if (dist <= 1) {
				// Adjacent or on tile — try stepping on / using
				s_fcBlockerRetries[bot.guid] = 0;
				bot.fcState = FloorChangeState::STEPPING_ON;
				return;
			}

			// Path to within 1 tile
			FindPathParams fpp;
			fpp.fullPathSearch = true;
			fpp.clearSight = false;
			fpp.allowDiagonal = true;
			fpp.keepDistance = false;
			fpp.maxSearchDist = PATH_MAX_DIST;
			fpp.minTargetDist = 1;
			fpp.maxTargetDist = 1;

			std::vector<Direction> dirList;
			if (g_game().map.getPathMatching(player, trans.pos, dirList, FrozenPathingConditionCall(trans.pos), fpp)) {
				s_fcBlockerRetries[bot.guid] = 0;
				botStartAutoWalk(bot, player,dirList);
			} else {
				// Pathfinding failed — try door first, then blocker with retry limit
				if (tryOpenDoors(bot, player, trans.pos)) {
					// Door opened toward stairs — retry pathfinding next tick
				} else if (tryPathToHuntDoor(bot, player)) {
					// Walking toward a hunt DOOR waypoint — will open when adjacent
				} else if (tryAttackBlockingMonster(bot)) {
					// Blocker found — retry with limit
					s_fcBlockerRetries[bot.guid]++;
					if (s_fcBlockerRetries[bot.guid] >= 15) {
						castLog(bot, "FC_WALK: Blocker retry limit reached, trying next transition");
						s_fcBlockerRetries[bot.guid] = 0;
						// 15 attempts is already a generous budget, so a planned portal gives up
						// immediately here rather than getting a second allowance.
						if (!fcGiveUpOnPlannedTrans(bot, trans, /*maxRetries=*/0)) {
							bot.fcTransIdx++;
							if (bot.fcTransIdx >= bot.fcTransitions.size()) {
								s_fcConsecutiveFailures[bot.guid]++;
								wpRankCursor(bot, WpRankEv::FC_FAIL); // #6
								resetFloorChange(bot);
							}
						}
					}
				} else {
					// No door, no blocker — try next transition.
					//
					// THIS is the branch that broke multi-floor navigation: it was the only
					// fcTransIdx++ site that logged nothing, so a planned portal was silently
					// swapped for a nearer one and the bot changed floor in the wrong place.
					// Unlike the blocker path it had no retry budget at all and gave up on the
					// first tick, so a single transient obstruction (another bot standing on the
					// path) was enough. Planned portals now get 3 attempts before quarantine.
					if (!fcGiveUpOnPlannedTrans(bot, trans, /*maxRetries=*/3)) {
						bot.fcTransIdx++;
						if (bot.fcTransIdx >= bot.fcTransitions.size()) {
							s_fcConsecutiveFailures[bot.guid]++;
							wpRankCursor(bot, WpRankEv::FC_FAIL); // #6
							resetFloorChange(bot);
						}
					}
				}
			}
			break;
		}

		case FloorChangeState::STEPPING_ON: {
			if (!player->listWalkDir.empty()) return;

			if (bot.fcTransIdx >= bot.fcTransitions.size()) {
				resetFloorChange(bot);
				return;
			}

			auto& trans = bot.fcTransitions[bot.fcTransIdx];
			// #198: a watched, unhurried bot stops and looks at the stairs (at most 1.5 s, one roll
			// per stair tile) before the step. No attempt is consumed while it waits.
			if (botMoveStairHold(bot, player, trans.pos)) return;
			int32_t dist = std::max(
				std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(trans.pos.x)),
				std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(trans.pos.y)));

			castLog(bot, fmt::format("FC_STEP: type={} pos=({},{},{}) dist={} attempt={} botPos=({},{},{})",
				trans.type, trans.pos.x, trans.pos.y, trans.pos.z, dist, bot.fcAttempts + 1,
				bot.currentPos.x, bot.currentPos.y, bot.currentPos.z));

			bot.fcPreZ = bot.currentPos.z;
			bot.fcAttempts++;

			if (dist == 0) {
				// Already on tile — check if USE item (sewer/ladder) that needs action
				if (bot.fcGoDown) {
					auto sewerItem = findSewerItem(trans.pos);
					if (sewerItem) {
						g_actions().useItem(player, trans.pos, 0, sewerItem, false);
						castLog(bot, fmt::format("FC: Used sewer {} at ({},{},{})",
							sewerItem->getID(), trans.pos.x, trans.pos.y, trans.pos.z));
						bot.fcState = FloorChangeState::VERIFYING;
						return;
					}
					// Shovel at dist=0: can't use while standing on it — move away first
					if (trans.type == "shovel" || isShovelHole(trans.pos)) {
						// Try cardinal directions to find a walkable adjacent tile
						static const Direction dirs[] = { DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST };
						bool moved = false;
						for (auto dir : dirs) {
							Position adjPos = bot.currentPos;
							switch (dir) {
								case DIRECTION_NORTH: adjPos.y--; break;
								case DIRECTION_EAST:  adjPos.x++; break;
								case DIRECTION_SOUTH: adjPos.y++; break;
								case DIRECTION_WEST:  adjPos.x--; break;
								default: break;
							}
							auto adjTile = g_game().map.getTile(adjPos);
							if (adjTile && !adjTile->hasFlag(TILESTATE_FLOORCHANGE) && adjTile->queryAdd(0, player, 1, FLAG_PATHFINDING) == RETURNVALUE_NOERROR) {
								g_game().internalMoveCreature(player, dir, FLAG_NOLIMIT);
								castLog(bot, fmt::format("FC: On shovel hole, moving away {} to use from dist=1", dir));
								moved = true;
								break;
							}
						}
						if (!moved) {
							castLog(bot, "FC: On shovel hole, can't move away — skipping transition");
							if (!fcGiveUpOnPlannedTrans(bot, trans, /*maxRetries=*/3)) {
								bot.fcTransIdx++;
								if (bot.fcTransIdx >= bot.fcTransitions.size()) {
									resetFloorChange(bot);
								}
							}
						}
						// Stay in STEPPING_ON — next tick at dist=1, shovel handler fires
						return;
					}
				} else {
					auto ladderItem = findLadderItem(trans.pos);
					if (ladderItem) {
						g_actions().useItem(player, trans.pos, 0, ladderItem, false);
						castLog(bot, fmt::format("FC: Used ladder {} at ({},{},{})",
							ladderItem->getID(), trans.pos.x, trans.pos.y, trans.pos.z));
						bot.fcState = FloorChangeState::VERIFYING;
						return;
					}
					// Rope at dist=0 — use rope action from current position
					if (trans.type == "rope" || isRopeSpot(trans.pos)) {
						auto tempRope = Item::CreateItem(ROPE_ITEM_ID, 1);
						if (tempRope) {
							g_actions().useItemEx(player, bot.currentPos, trans.pos, 0, tempRope, false);
							castLog(bot, fmt::format("FC: Used rope at ({},{},{})",
								trans.pos.x, trans.pos.y, trans.pos.z));
						}
						bot.fcState = FloorChangeState::VERIFYING;
						return;
					}
				}
				// Step-on tile but z didn't change — go to VERIFYING to retry or try next
				bot.fcState = FloorChangeState::VERIFYING;
				return;
			}

			if (dist == 1) {
				// Check for USE items: ladders (UP) and sewers (DOWN)
				auto tileUseItem = findLadderItem(trans.pos);
				bool isLadder = tileUseItem != nullptr;
				bool isSewer = false;
				if (!isLadder && bot.fcGoDown) {
					tileUseItem = findSewerItem(trans.pos);
					isSewer = tileUseItem != nullptr;
				}

				// Check for shovel holes and rope spots
				// #298: a "shovel" transition whose pile is already open (dug by this bot's last
				// attempt, or by anyone in the last 10 min) is a hole: the step-on branch below.
				bool isShovelHoleTile = (!isLadder && !isSewer && bot.fcGoDown &&
					(trans.type == "shovel" || isShovelHole(trans.pos)) && !isOpenedShovelHole(trans.pos));
				bool isRopeSpotTile = (!isLadder && !bot.fcGoDown &&
					(trans.type == "rope" || isRopeSpot(trans.pos)));

				if ((!bot.fcGoDown && isLadder) || (bot.fcGoDown && isSewer)) {
					// Ladder UP or sewer DOWN: use item action
					g_actions().useItem(player, trans.pos, 0, tileUseItem, false);
					castLog(bot, fmt::format("FC: Used {} {} at ({},{},{})",
						isLadder ? "ladder" : "sewer",
						tileUseItem->getID(), trans.pos.x, trans.pos.y, trans.pos.z));
					bot.fcState = FloorChangeState::VERIFYING;
				} else if (isShovelHoleTile) {
					// Shovel: use FROM adjacent position ON the stone pile (don't step on it).
					// #298: through castToolAt, which aims at the pile's own stack index. Stackpos 0
					// handed onUseShovel the sand under a stacked 867 (a scarab dig, never the hole).
					uint16_t hit = 0;
					const Position from = player->getPosition();
					const bool used = castToolAt(bot, SHOVEL_ITEM_ID, trans.pos, &hit);
					noteShovelUse(bot, "fc", trans.pos, hit, used, from); // #443
					castLog(bot, fmt::format("FC: Used shovel at ({},{},{}) from ({},{},{})",
						trans.pos.x, trans.pos.y, trans.pos.z,
						bot.currentPos.x, bot.currentPos.y, bot.currentPos.z));
					noteObstacle(bot, "fc_shovel", trans.pos,
						player->getPosition().z != trans.pos.z ? "ok" : isOpenedShovelHole(trans.pos) ? "opened" : used ? "used" : "fail",
						hit);
					bot.fcState = FloorChangeState::VERIFYING;
				} else if (isRopeSpotTile) {
					// Rope: step onto the rope spot first, next tick at dist=0 will use rope
					int32_t dx = static_cast<int32_t>(trans.pos.x) - static_cast<int32_t>(bot.currentPos.x);
					int32_t dy = static_cast<int32_t>(trans.pos.y) - static_cast<int32_t>(bot.currentPos.y);
					Direction dir;
					if (dx == 0 && dy == -1) dir = DIRECTION_NORTH;
					else if (dx == 1 && dy == 0) dir = DIRECTION_EAST;
					else if (dx == 0 && dy == 1) dir = DIRECTION_SOUTH;
					else if (dx == -1 && dy == 0) dir = DIRECTION_WEST;
					else if (dx == 1 && dy == -1) dir = DIRECTION_NORTHEAST;
					else if (dx == 1 && dy == 1) dir = DIRECTION_SOUTHEAST;
					else if (dx == -1 && dy == 1) dir = DIRECTION_SOUTHWEST;
					else dir = DIRECTION_NORTHWEST;

					g_game().internalMoveCreature(player, dir, FLAG_NOLIMIT);
					castLog(bot, fmt::format("FC: Stepping onto rope spot at ({},{},{})",
						trans.pos.x, trans.pos.y, trans.pos.z));
					// Stay in STEPPING_ON — next tick at dist=0, rope handler fires
				} else {
					// Stairs up/down, holes, trapdoors: step onto the tile
					int32_t dx = static_cast<int32_t>(trans.pos.x) - static_cast<int32_t>(bot.currentPos.x);
					int32_t dy = static_cast<int32_t>(trans.pos.y) - static_cast<int32_t>(bot.currentPos.y);
					Direction dir;
					if (dx == 0 && dy == -1) dir = DIRECTION_NORTH;
					else if (dx == 1 && dy == 0) dir = DIRECTION_EAST;
					else if (dx == 0 && dy == 1) dir = DIRECTION_SOUTH;
					else if (dx == -1 && dy == 0) dir = DIRECTION_WEST;
					else if (dx == 1 && dy == -1) dir = DIRECTION_NORTHEAST;
					else if (dx == 1 && dy == 1) dir = DIRECTION_SOUTHEAST;
					else if (dx == -1 && dy == 1) dir = DIRECTION_SOUTHWEST;
					else dir = DIRECTION_NORTHWEST;

					g_game().internalMoveCreature(player, dir, FLAG_NOLIMIT);
					bot.fcState = FloorChangeState::VERIFYING;
				}
			} else {
				bot.fcState = FloorChangeState::WALKING_TO;
			}
			break;
		}

		case FloorChangeState::VERIFYING: {
			// Update position
			bot.currentPos = player->getPosition();

			const auto plannedHop = s_plannedFc.find(bot.guid);
			const bool sameFloorTeleport = plannedHop != s_plannedFc.end() && bot.fcTransIdx < bot.fcTransitions.size()
				&& bot.fcTransitions[bot.fcTransIdx].pos == plannedHop->second.portal.pos
				&& cameOutOfTeleport(bot.currentPos, plannedHop->second.portal);
			if (bot.currentPos.z != bot.fcPreZ || sameFloorTeleport) {
				// #230: a z change far from the stair being stepped is a RELOCATION (boat, death respawn,
				// party regroup teleport, rescue) that landed while this FC was still in flight -- not the
				// bot taking a wrong stair. Soak 2026-11-24: all 11 [FC_UNPLANNED] were this, 40-1573 tiles
				// off. Nothing about this portal was learned: reset without a verdict (no unplanned/
				// wrong-z/success accounting) and let the caller re-plan from where the bot now is.
				// Teleport portals legitimately land far away and are judged below as before.
				if (bot.fcTransIdx < bot.fcTransitions.size()) {
					const Position stepPos = bot.fcTransitions[bot.fcTransIdx].pos;
					const int32_t fromStep = std::max(
						std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(stepPos.x)),
						std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(stepPos.y)));
					if (fromStep > FC_RELOCATED_DIST) {
						const auto stepTile = g_game().map.getTile(stepPos);
						const auto plannedTpIt = s_plannedFc.find(bot.guid);
						const bool teleportPortal = (stepTile && stepTile->hasFlag(TILESTATE_TELEPORT))
							|| (plannedTpIt != s_plannedFc.end() && plannedTpIt->second.portal.pos == stepPos
							    && plannedTpIt->second.portal.kind == botnav::ZPortalKind::TELEPORT);
						if (!teleportPortal) {
							botlog::debug("[FC_RELOCATED] bot='{}' at ({},{},{}) step=({},{},{}) dist={} preZ={} planned={} -> reset, not judged",
								bot.name, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, stepPos.x, stepPos.y,
								stepPos.z, fromStep, bot.fcPreZ, plannedTpIt != s_plannedFc.end() ? 1 : 0);
							resetFloorChange(bot);
							break;
						}
					}
				}
				// TRUE MULTI-FLOOR: a planned hop verifies against its PLANNED
				// landing floor, not the toward-target heuristic below — a
				// multi-hop route may legitimately step AWAY from the target
				// floor (up-first-then-down through another wing).
				auto plannedIt = s_plannedFc.find(bot.guid);
				const bool traversedPlanned = plannedIt != s_plannedFc.end()
					&& bot.fcTransIdx < bot.fcTransitions.size()
					&& bot.fcTransitions[bot.fcTransIdx].pos == plannedIt->second.portal.pos
					&& bot.fcPreZ == plannedIt->second.portal.pos.z;
				if (traversedPlanned) {
					const uint8_t expectedZ = plannedIt->second.portal.landing.z;
					// #213: the right FLOOR is not proof of the right PORTAL. A stray step onto another
					// stair on the way to the planned one also reaches expectedZ, and used to be logged
					// as PLANNED HOP OK and stamped as the portal just used. Judge the landing tile too
					// (Chebyshev <= 2 of the planned landing: the game may snap it by a tile). An
					// unplanned landing is nobody's fault -- the planned portal was never tried -- so
					// no blacklist, no failure strike and no justUsed stamp: reset and let the caller
					// re-plan toward the original goal from where the bot now stands.
					const Position& plannedLanding = plannedIt->second.portal.landing;
					const int32_t landingOff = std::max(
						std::abs(static_cast<int32_t>(bot.currentPos.x) - static_cast<int32_t>(plannedLanding.x)),
						std::abs(static_cast<int32_t>(bot.currentPos.y) - static_cast<int32_t>(plannedLanding.y)));
					// Loop guard: the SAME planned portal landing off twice within 2 min for one bot means
					// the graph's landing for it is wrong, not that the bot strayed -- fall through to
					// the old verdicts below (wrong-z quarantine / accept), so this can never ping-pong.
					auto& lastUnplanned = s_fcUnplannedLast[bot.guid];
					const uint64_t plannedKey = botTileKey(plannedIt->second.portal.pos);
					const bool repeatOffender = lastUnplanned.first == plannedKey
						&& OTSYS_TIME() - lastUnplanned.second < 120000;
					if (plannedIt->second.portal.kind != botnav::ZPortalKind::TELEPORT && landingOff > 2 && !repeatOffender) {
						lastUnplanned = { plannedKey, OTSYS_TIME() };
						castLog(bot, fmt::format("FC_VERIFY: UNPLANNED HOP z={}->{} at ({},{},{}) -- planned {} at ({},{},{}) "
							"lands ({},{},{}); re-planning from here",
							bot.fcPreZ, bot.currentPos.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z,
							botnav::zPortalKindName(plannedIt->second.portal.kind), plannedIt->second.portal.pos.x,
							plannedIt->second.portal.pos.y, plannedIt->second.portal.pos.z, plannedLanding.x,
							plannedLanding.y, plannedLanding.z));
						botlog::debug("[FC_UNPLANNED] bot='{}' at ({},{},{}) planned=({},{},{}) landing=({},{},{}) off={}",
							bot.name, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z, plannedIt->second.portal.pos.x,
							plannedIt->second.portal.pos.y, plannedIt->second.portal.pos.z, plannedLanding.x,
							plannedLanding.y, plannedLanding.z, landingOff);
						s_fcUnplannedHops++;
						s_plannedFc.erase(plannedIt);
						resetFloorChange(bot);
						break;
					}
					if (bot.currentPos.z == expectedZ) {
						castLog(bot, fmt::format("FC_VERIFY: PLANNED HOP OK z={}->{} at ({},{},{})",
							bot.fcPreZ, bot.currentPos.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z));
						s_zHopOk++;
						// Remember it so the next plan cannot immediately send us back through
						// the same portal (the z7<->z6 ping-pong on one staircase).
						s_zLastPortalUsed[bot.guid] = {
							botTileKey(plannedIt->second.portal.pos),
							OTSYS_TIME() + Z_LAST_PORTAL_GUARD_MS
						};
						bot.huntIgnoredMonsters.clear();
						s_fcConsecutiveFailures.erase(bot.guid);
						s_lastFcPositions[bot.guid] = {
							Position(bot.fcTargetPos.x, bot.fcTargetPos.y, bot.fcPreZ),
							bot.currentPos
						};
						s_plannedFc.erase(plannedIt);
						resetFloorChange(bot);
						break;
					}
					// Landed on an unexpected floor — the portal is not what the
					// graph thought it was. Quarantine it and replan next tick.
					castLog(bot, fmt::format("FC_VERIFY: PLANNED HOP WRONG-Z z={}->{} expected {} — blacklisting portal",
						bot.fcPreZ, bot.currentPos.z, expectedZ));
					zBlacklistPortal(plannedIt->second.portal.pos, "verify_wrongz");
					s_plannedFc.erase(plannedIt);
					s_zHopFail++;
					s_fcConsecutiveFailures[bot.guid]++;
					wpRankCursor(bot, WpRankEv::FC_FAIL); // #6
					resetFloorChange(bot);
					break;
				}
				// A z-change happened. Before accepting it as success, verify it moved us
				// TOWARD the target floor. A wrong-direction hop (e.g. stepping a reverse
				// staircase) must NOT count as progress, else the depot cross-z walk
				// ping-pongs up/down the same stairwell — the user-reported "up and down
				// the stairs" at multi-floor depots. The gate applies only when fcPreZ is
				// valid (set in STEPPING_ON, before any internalMoveCreature) AND the target
				// is on a different floor than the one we stepped from; otherwise fall back
				// to the legacy any-z-change=success semantics (e.g. PK/PvP z-pursuit of a
				// mobile target whose precise floor we don't track here).
				const bool wentDown = (bot.currentPos.z > bot.fcPreZ);
				const bool targetFloorKnown = (bot.fcPreZ != 0 && bot.fcTargetPos.z != bot.fcPreZ);
				if (targetFloorKnown && wentDown != (bot.fcTargetPos.z > bot.fcPreZ)) {
					// Wrong direction — do NOT erase the failure counter; accrue it so the
					// >=5 startFloorChange pause + the depot retry/blacklist guards take over
					// instead of looping. Reset so the handler re-derives a fresh,
					// correct-direction FC from the bot's new floor next tick (fcTransitions
					// here were scanned for the old floor and are now stale).
					castLog(bot, fmt::format("FC_VERIFY: WRONG-DIR z={}->{} target.z={} — not progress, resetting",
						bot.fcPreZ, bot.currentPos.z, bot.fcTargetPos.z));
					s_fcConsecutiveFailures[bot.guid]++;
					wpRankCursor(bot, WpRankEv::FC_FAIL); // #6
					resetFloorChange(bot);
					break;
				}
				// Success — clear ignored monsters since reachability
				// changes completely on a different z-level
				castLog(bot, fmt::format("FC_VERIFY: SUCCESS z={}->{} at ({},{},{})",
					bot.fcPreZ, bot.currentPos.z, bot.currentPos.x, bot.currentPos.y, bot.currentPos.z));
				bot.huntIgnoredMonsters.clear();
				s_fcConsecutiveFailures.erase(bot.guid);
				// Save FC positions for z-mismatch recovery (walk back if route fails)
				s_lastFcPositions[bot.guid] = {
					Position(bot.fcTargetPos.x, bot.fcTargetPos.y, bot.fcPreZ),  // pre-FC position (old z)
					bot.currentPos  // post-FC position (new z)
				};
				resetFloorChange(bot);
			} else {
				castLog(bot, fmt::format("FC_VERIFY: FAIL z still {} after attempt {}/3 at ({},{},{})",
					bot.currentPos.z, bot.fcAttempts,
					bot.currentPos.x, bot.currentPos.y, bot.currentPos.z));
				if (bot.fcAttempts < 3) {
					bot.fcState = FloorChangeState::STEPPING_ON;
				} else {
					// Three STEPPING_ON attempts already used the item and the z did not change —
					// that is a real "this portal does not work" signal, so a planned portal is
					// quarantined immediately rather than given a further allowance.
					// `trans` is not in scope in this case block; index defensively.
					const bool idxValid = bot.fcTransIdx < bot.fcTransitions.size();
					if (!idxValid || !fcGiveUpOnPlannedTrans(bot, bot.fcTransitions[bot.fcTransIdx], /*maxRetries=*/0)) {
						// Try next transition
						bot.fcTransIdx++;
						bot.fcAttempts = 0;
						if (bot.fcTransIdx >= bot.fcTransitions.size()) {
							s_fcConsecutiveFailures[bot.guid]++;
							wpRankCursor(bot, WpRankEv::FC_FAIL); // #6
							castLog(bot, "FC_VERIFY: All transitions exhausted — resetting");
							resetFloorChange(bot);
						} else {
							castLog(bot, fmt::format("FC_VERIFY: Trying next transition idx={}",
								bot.fcTransIdx));
							bot.fcState = FloorChangeState::WALKING_TO;
						}
					}
				}
			}
			break;
		}

		default:
			resetFloorChange(bot);
			break;
	}
}

