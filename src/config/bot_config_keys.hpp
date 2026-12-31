/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (C) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 */

#pragma once

// ============================================================================
// BOT_NAV_REALISM tunables — the ONE place a bot nav key is declared.
//
// Every bot config key used to be written twice: once as a ConfigKey_t enumerator
// in config_enums.hpp and once as a load*Config call in configmanager.cpp. Adding a
// tunable meant editing both, and forgetting the second half compiles cleanly and
// then silently reads 0/false at runtime — a failure that looks like a behavior bug,
// not a build mistake. This table generates both, so the two cannot drift.
//
// Adding a tunable is now: one line here + one line in config.lua. Note that it
// still needs a FULL rebuild (this header feeds the main binary's enum), which is
// the accepted trade for config.lua being the single source of truth — see the
// "Bot config lives ONLY in config.lua" rule in .claude/CLAUDE.md.
//
// Defaults are OFF/neutral by design: the Phase 1.5 registration rebuild changed no
// behavior, and later .so-only phases flip values in config.lua without a rebuild.
// ============================================================================

// INT(enum, luaKey, default) / BOOL(enum, luaKey, default) / STR(enum, luaKey, default)
#define BOT_NAV_REALISM_CONFIG_KEYS(INT, BOOL, STR)                                  \
	/* Phase 4a: per-bot A* cost jitter mask (0 = off, clamped to <= 7) */            \
	INT (BOT_NAV_JITTER_MASK,              "botNavJitterMask",              0)        \
	/* Phase 7: persistent per-route lane offset */                                   \
	BOOL(BOT_LANE_ENABLE,                  "botLaneEnable",                 false)    \
	/* Phase 7: waypoints to hold center after a lane-recovery trigger */             \
	INT (BOT_LANE_RECOVERY_WPS,            "botLaneRecoveryWps",            4)        \
	/* Phase 6: closed-loop awake-tick pathfind/scan/plan budget */                   \
	BOOL(BOT_AWAKE_BUDGET_ENABLE,          "botAwakeBudgetEnable",          false)    \
	/* Phase 6: served PATHFIND requests/tick at the >30ms load tier */               \
	INT (BOT_AWAKE_PATHFIND_PER_TICK_MID,  "botAwakePathfindPerTickMid",    8)        \
	/* Phase 6: served PATHFIND requests/tick at the >60ms load tier */               \
	INT (BOT_AWAKE_PATHFIND_PER_TICK_HIGH, "botAwakePathfindPerTickHigh",   3)        \
	/* Phase 6: % of unobserved bots running SCAN/PLAN per window (>60ms tier) */     \
	INT (BOT_AWAKE_ROTATE_PCT,             "botAwakeRotatePct",             50)       \
	/* Phase 6: rotation window length */                                             \
	INT (BOT_AWAKE_ROTATE_WINDOW_SEC,      "botAwakeRotateWindowSec",       30)       \
	/* Phase 8: csv of towns using the nav graph ("" = off, "all" = every town) */    \
	STR (BOT_NAV_GRAPH_TOWNS,              "botNavGraphTowns",              "")       \
	/* Phase 9: chance to re-sample among equal-cost routes at a junction */          \
	INT (BOT_JUNCTION_SWITCH_PCT,          "botJunctionSwitchPct",          20)       \
	/* Phase 10: chance to dwell + look around at a NODE arrival */                   \
	INT (BOT_JITTER_DWELL_PCT,             "botJitterDwellPct",             0)        \
	/* Phase 10: dwell duration min */                                                \
	INT (BOT_JITTER_DWELL_MIN_MS,          "botJitterDwellMinMs",           1000)     \
	/* Phase 10: dwell duration max */                                                \
	INT (BOT_JITTER_DWELL_MAX_MS,          "botJitterDwellMaxMs",           8000)     \
	/* Phase 10: chance to change destination mid-route */                            \
	INT (BOT_JITTER_REROLL_PCT,            "botJitterRerollPct",            0)        \
	/* Phase 10: chance to walk back then resume ("forgot something") */              \
	INT (BOT_JITTER_UTURN_PCT,             "botJitterUturnPct",             0)        \
	/* Phase 10: chance to pause at an NPC a leg passes ("shop window") */            \
	INT (BOT_JITTER_WINDOW_PCT,            "botJitterWindowPct",            0)        \
	/* Roll chance (0-100) that a bot walks to an NPC in its own town. One of two        \
	   automatic consumers of the scoped route planner (the other is botFishPct).        \
	   DEFAULT 0 = structurally unreachable (uniform_random(1,100) is never <= 0),        \
	   so the NPC block costs zero CPU, not merely zero selection odds. Raise only once   \
	   the planner is proven via `/cavebot <bot> goto x,y,z`, which drives the same code. */\
	INT (BOT_NPC_VISIT_PCT,                "botNpcVisitPct",                0)        \
	/* Phase 4b: scatter bots along a route's phase on entry (anti-lockstep) */       \
	BOOL(BOT_ROUTE_PHASE_DESYNC,           "botRoutePhaseDesync",           false)

// ============================================================================
// BOT_SUPPLY_REALISM tunables — potions, food, rune crafting, fishing.
//
// Same X-macro contract as the table above: one line here generates the
// ConfigKey_t enumerator, the configmanager.cpp load call, and the
// `/cavebot botcfg` dump row, so the three can never drift.
//
// Split into its own table purely for readability — these are supply/idle
// behaviours, not navigation. Both tables are expanded side by side at the
// same three sites.
// ============================================================================
#define BOT_ACTIVITY_CONFIG_KEYS(INT, BOOL, STR)                                     \
	/* --- Potions + food: fire in ANY state while the bot is awake --- */            \
	/* chance per eligible check (checks run on the 500ms heal cadence) */            \
	INT (BOT_POTION_CHANCE_PCT,            "botPotionChancePct",            8)        \
	/* per-bot floor between sips, so a chance hit can't machine-gun */               \
	INT (BOT_POTION_MIN_INTERVAL_MS,       "botPotionMinIntervalMs",        20000)    \
	INT (BOT_FOOD_CHANCE_PCT,              "botFoodChancePct",              6)        \
	INT (BOT_FOOD_MIN_INTERVAL_MS,         "botFoodMinIntervalMs",          60000)    \
	/* --- Rune crafting: idle in place >10s, OR fishing. Never while hunting. --- */ \
	INT (BOT_RUNECRAFT_CHANCE_PCT,         "botRuneCraftChancePct",         10)       \
	INT (BOT_RUNECRAFT_INTERVAL_MIN_MS,    "botRuneCraftIntervalMinMs",     8000)     \
	INT (BOT_RUNECRAFT_INTERVAL_MAX_MS,    "botRuneCraftIntervalMaxMs",     25000)    \
	/* top up mana for the conjure — an idle bot's mana is otherwise unused */        \
	BOOL(BOT_RUNECRAFT_REFILL_MANA,        "botRuneCraftRefillMana",        true)     \
	/* --- Fishing: awake, in a town, chosen at reroll like any other POI --- */      \
	/* DEFAULT 0 = structurally unreachable, same rollout as botNpcVisitPct. Prove    \
	   with `/cavebot fishspots` + a manual goto to a stand tile BEFORE raising. */    \
	INT (BOT_FISH_PCT,                     "botFishPct",                    0)        \
	/* relative weight of the water candidate against depot/temple/boat/shop/npc.     \
	   Mirrors botPoiWeightNpc: botFishPct is eligibility, this is the share. */       \
	/* eligibility radius from the bot, matching the planner's own reach */           \
	INT (BOT_FISH_MAX_DIST,                "botFishMaxDist",                150)      \
	INT (BOT_FISH_MAX_DZ,                  "botFishMaxDz",                  7)        \
	/* cast cadence once standing at the shore */                                     \
	INT (BOT_FISH_CAST_INTERVAL_MIN_MS,    "botFishCastIntervalMinMs",      1000)     \
	INT (BOT_FISH_CAST_INTERVAL_MAX_MS,    "botFishCastIntervalMaxMs",      2000)     \
	/* how long one fishing session lasts before the walk home */                     \
	INT (BOT_FISH_DURATION_MIN_SEC,        "botFishDurationMinSec",         120)      \
	INT (BOT_FISH_DURATION_MAX_SEC,        "botFishDurationMaxSec",         420)      \
	/* grid-thinning cap so spots spread along a shore instead of clustering */       \
	INT (BOT_FISH_MAX_SPOTS_PER_TOWN,      "botFishMaxSpotsPerTown",        64)       \
	/* Cross-floor ceiling, in both places a fishing decision can cross a floor:      \
	   the prebuilt index's eligibility filter, and selectFishingSpot's live retry   \
	   on neighbouring floors when the bot's own floor has no water at all (both     \
	   bot_supply.cpp). Effective cap is min(this, botFishMaxDz). Keep this small —  \
	   z8+ shoreline is mostly cave water, and every extra floor also multiplies     \
	   the worst-case cost of that live retry (one more FISH_LOS_PROBE_BUDGET-sized  \
	   scan per floor, both directions). */                                         \
	INT (BOT_FISH_Z_BAND,                  "botFishZBand",                  1)        \
	/* --- Support spells: any awake state EXCEPT hunting (the slot rune crafting     \
	   vacated). Self-target, non-aggressive buffs/heals/cures, filtered per bot by   \
	   vocation, level, cooldown and mana. Fires while WALKING too, which is the      \
	   point — a bot keeping utani hur up on the road is what reads as a player.      \
	                                                                                  \
	   APPEND NEW KEYS AT THE END OF THIS TABLE, never in the middle. The X-macro     \
	   generates the ConfigKey_t enumerators in order, so an insertion shifts the     \
	   VALUE of every key below it. Binary and .so are rebuilt together here, so that \
	   is harmless today — but the documented fast path is a .so-ONLY rebuild, and    \
	   after a mid-table insert a .so-only build would leave the two disagreeing and  \
	   every shifted key would silently read its neighbour's value. Appended keys     \
	   degrade to "the new key reads 0" instead, which is loud and obvious. */        \
	INT (BOT_SUPPORT_SPELL_CHANCE_PCT,      "botSupportSpellChancePct",      35)      \
	INT (BOT_SUPPORT_SPELL_INTERVAL_MIN_MS, "botSupportSpellIntervalMinMs",  15000)   \
	INT (BOT_SUPPORT_SPELL_INTERVAL_MAX_MS, "botSupportSpellIntervalMaxMs",  45000)   \
	/* --- Quests. Not hunts: a quest is a linear one-shot walkthrough that runs      \
	   travel_to -> hunt_patrol -> travel_from once, and it is SHARED between bots    \
	   rather than 1-bot-reserved like a hunt spawn. The cooldown gates how soon the  \
	   next bot may START the same quest; it does not prevent overlap, since these    \
	   walkthroughs run 5-15+ minutes. Neither existing table above is a thematic fit \
	   for quest scheduling, so these live here as a deliberate exception — appended  \
	   at the end, per the rule directly above. */                                    \
	INT (BOT_QUEST_SCRIPT_COOLDOWN_SEC,     "botQuestScriptCooldownSec",     180)     \
	/* Share of bots eligible to run quests at all, as a percentage, applied as       \
	   (guid % 100) < pct at registration. Was hardcoded (guid % 20 == 0) = 5%. */    \
	INT (BOT_QUEST_BOT_PCT,                 "botQuestBotPct",                5)       \
	/* --- House visits. An awake bot walks to a bot-owned house in the town it is    \
	   standing in, opens the door, and idles at one interior tile on the ENTRY FLOOR \
	   (same-floor only, deliberately — see BOT_HOUSE_VISIT_PLAN.md §2.0), optionally \
	   greeting a hireling, standing at a locker, or training at a dummy. Appended at \
	   the end per the rule above. */                                                 \
	/* Master switch for the ACCESS grant in House::getHouseAccessLevel — bots become \
	   sub-owners of every bot-owned house. Independent of the visit roll below: with \
	   this on and the roll at 0, bots still reach house interiors through the depot  \
	   dwell's PZ roam, which is accepted. OFF = byte-identical to pre-feature. */    \
	BOOL(BOT_HOUSE_ACCESS_ENABLE,           "botHouseAccessEnable",          false)   \
	/* The account whose houses count as bot-owned (bots share account 65000). */     \
	INT (BOT_HOUSE_ACCOUNT_ID,              "botHouseAccountId",             65000)   \
	/* #78 bot guilds (data/bot/authored/bot_guilds.csv): reconcile the real guild    \
	   tables at engine load (async, bot-DB worker) and use alliances as PvP and      \
	   party sides (#79). The bot account is botHouseAccountId. OFF = no guild        \
	   query, no write, every relation neutral (pre-feature behaviour). */            \
	BOOL(BOT_GUILDS_ENABLE,                 "botGuildsEnable",               true )   \
	/* Roll (0-100) that the house candidate is OFFERED when an awake bot rolls a     \
	   POI. Gates the ENTIRE block, so 0 is structurally unreachable — uniform_random \
	   (1,100) is never <= 0 — not merely improbable. Mirrors botNpcVisitPct. */      \
	INT (BOT_HOUSE_VISIT_PCT,               "botHouseVisitPct",              0)       \
	/* Relative weight of the house candidate against depot/temple/boat/npc/water. */ \
	/* How long the bot stays inside, in seconds. */                                  \
	INT (BOT_HOUSE_IDLE_MIN_SEC,            "botHouseIdleMinSec",            120)     \
	INT (BOT_HOUSE_IDLE_MAX_SEC,            "botHouseIdleMaxSec",            600)     \
	/* Reach cap on the house entry, in tiles (same as the NPC visit's). */           \
	INT (BOT_HOUSE_MAX_DIST,                "botHouseMaxDist",               150)     \
	/* Concurrent visitors per house. */                                              \
	INT (BOT_HOUSE_MAX_OCCUPANTS,           "botHouseMaxOccupants",          2)       \
	/* Chance to perform a sub-activity when the house HAS one (else plain idle). */  \
	/* Seconds to reach the exact interior tile after first setting foot in the       \
	   house; on expiry the bot settles where it stands and downgrades to plain idle  \
	   (or abandons the visit if it never got inside). */                             \
	INT (BOT_HOUSE_SETTLE_SEC,              "botHouseSettleSec",             45)

// ============================================================================
// BOT_MARKET_ACCEPT tunables — how bots decide to accept a REAL player's market
// offer. Third table, expanded at the same three sites as the two above.
//
// Replaces the old hardcoded BUY_DEAL_THRESHOLD/BUY_DEAL_PROBABILITY/
// FULFILL_THRESHOLD/FULFILL_PROBABILITY constants in bot_market_data.lua. The old
// model gave each FIRE a budget of 1-3 acceptances taken in price order, which let
// whichever player held the cheapest offers absorb the whole budget. The model here
// is one independent roll PER OFFER, so every order of every player gets the same
// chance on every fire and there is no cross-player budget to monopolise.
// ============================================================================
#define BOT_MARKET_CONFIG_KEYS(INT, BOOL, STR)                                       \
	/* Random seconds between accept sweeps (one roll per real offer per sweep). */    \
	INT (BOT_MARKET_ACCEPT_INTERVAL_MIN_SEC, "botMarketAcceptIntervalMinSec", 900)     \
	INT (BOT_MARKET_ACCEPT_INTERVAL_MAX_SEC, "botMarketAcceptIntervalMaxSec", 2700)    \
	/* Per-OFFER chance (0-100) that a sweep considers that offer at all. 0 disables   \
	   the whole pass — uniform_random(1,100) is never <= 0. */                        \
	INT (BOT_MARKET_ACCEPT_CHANCE_PCT,       "botMarketAcceptChancePct",      20)      \
	/* Bot BUYS a player's SELL offer when price <= ref * thisPct/100. Above 100 on    \
	   purpose: bots are willing to overpay slightly, which is what makes a player's   \
	   fairly-priced listing actually sell. */                                         \
	INT (BOT_MARKET_SELL_CEILING_PCT,        "botMarketSellCeilingPct",       110)     \
	/* Bot SELLS into a player's BUY offer when price >= ref * thisPct/100. */         \
	INT (BOT_MARKET_BUY_FLOOR_PCT,           "botMarketBuyFloorPct",          95)      \
	/* Milliseconds between the individual acceptances a sweep decided on. Each        \
	   Game.botAcceptMarketOffer does synchronous DB work on the dispatcher (two       \
	   offline player loads, two history appends, a delete and possibly a full         \
	   savePlayer), so a sweep NEVER settles them in one tick — it paces them. */      \
	INT (BOT_MARKET_ACCEPT_DRAIN_MS,         "botMarketAcceptDrainMs",        400)     \
	/* ── No-reference guards ──────────────────────────────────────────────────       \
	   An item with no market_max and no NPC price has no value the server knows, so   \
	   the price gate above has nothing to compare against and the offer would be      \
	   accepted at whatever the player typed. Measured on the live table that set is   \
	   56 items and is almost entirely FREE-TO-FARM TRASH (wooden trash, stone         \
	   rubbish, rotten meat, broken bottle, box, chest), which is what makes it        \
	   dangerous rather than harmless: a player can obtain unlimited quantities and    \
	   list them at up to 999,999,999,999 gp/unit (the engine's own cap, game.cpp).    \
	   The bot's funds check is NOT a bound — a hibernated bot's debit is never saved  \
	   (see the skip-save note in game_bot_market.cpp), so its balance is re-read at   \
	   full value on every accept and never depletes.                                  \
	                                                                                   \
	   Set MaxUnitPrice to 999999999999 to get literal "accept whatever is listed". */ \
	/* Bot BUYS a no-ref item only at or below this many gp PER UNIT. Per-unit, not    \
	   per-total: a total cap would reject a legitimate 64000-stack of 1gp junk. */    \
	INT (BOT_MARKET_NOREF_MAX_UNIT_PRICE,    "botMarketNorefMaxUnitPrice",    10)      \
	/* Bot SELLS a no-ref item only at or above this many gp per unit. The BUY branch  \
	   CONJURES the goods with no depot debit, so without a floor a player could bait  \
	   free items at 1gp each. */                                                      \
	INT (BOT_MARKET_NOREF_MIN_UNIT_PRICE,    "botMarketNorefMinUnitPrice",    20)      \
	/* Total gold a single sweep may move through no-ref acceptances. The per-unit cap \
	   bounds ONE order; this bounds the other axis — a player may hold up to          \
	   maxMarketOffersAtATimePerPlayer offers and every one gets its own roll, so      \
	   per-order caps alone scale linearly with order count. Ref'd offers are never    \
	   charged to this budget and keep draining after it is exhausted. */               \
	INT (BOT_MARKET_NOREF_FIRE_GOLD_BUDGET,  "botMarketNorefFireGoldBudget",  1000000)

// ============================================================================
// BOT_PARTY_TRAIL_FOLLOW tunables — party support bots walk the route their
// leader actually took (a per-party breadcrumb trail of the leader's footsteps)
// instead of teleporting to the leader; teleport survives only as a watchdog.
// See implementation_plans/BOT_PARTY_TRAIL_FOLLOW.md.
//
// Fourth table, expanded at the same three sites as the tables above. A NEW
// table appended after the last one, so no existing enumerator value shifts
// (see the append rule documented in BOT_ACTIVITY_CONFIG_KEYS).
// ============================================================================
#define BOT_PARTY_TRAIL_CONFIG_KEYS(INT, BOOL, STR)                                  \
	/* Master kill switch. false = today's teleport behavior, bit-identical. Flip    \
	   in config.lua only after ~24h of [PTRAIL] baseline has been collected. */      \
	BOOL(BOT_PARTY_TRAIL_ENABLE,           "botPartyTrailEnable",           false)    \
	/* Also walk the trail for HUMAN-led parties (doPartyFollow). */                  \
	BOOL(BOT_PARTY_TRAIL_HUMAN_LEAD,       "botPartyTrailHumanLead",        true)     \
	/* No-progress watchdog: cursor makes no progress this long -> teleport. */       \
	INT (BOT_PARTY_TRAIL_STUCK_MS,         "botPartyTrailStuckMs",          30000)    \
	/* Hard lag cap: follower this many tiles behind the trail -> teleport. */        \
	INT (BOT_PARTY_TRAIL_MAX_LAG_TILES,    "botPartyTrailMaxLagTiles",      40)       \
	/* Breadcrumb ring size per leader. */                                            \
	INT (BOT_PARTY_TRAIL_MAX_NODES,        "botPartyTrailMaxNodes",         256)      \
	/* Tiles per A* leg while replaying the trail. */                                 \
	INT (BOT_PARTY_TRAIL_HORIZON,          "botPartyTrailHorizon",          10)       \
	/* Trail staleness: nodes older than this are never anchor candidates, and an     \
	   idle trail is re-recorded rather than resumed (hibernate/re-wake safety). */   \
	INT (BOT_PARTY_TRAIL_MAX_AGE_MS,       "botPartyTrailMaxAgeMs",         15000)    \
	/* Straggler distance that holds a BOT leader's waypoint advancement. */          \
	INT (BOT_PARTY_LEADER_WAIT_DIST,       "botPartyLeaderWaitDist",        9)       \
	/* Max hold before the leader advances anyway. */                                 \
	INT (BOT_PARTY_LEADER_WAIT_MAX_MS,     "botPartyLeaderWaitMaxMs",       20000)    \
	/* ROUND2 B: reroll weight for STARTING a party hunt. Applies to ALL vocations —  \
	   the leader is elected EK > RP > initiator, so this is no longer an EK-only     \
	   knob and is funded from botRerollWeightHunt (25 -> 13) rather than from the    \
	   travel tail. Ladder: idle 15 / POI 35 / hunt 13 / party 22 / travel tail 15. */\
	/* Max % of LOGGED-IN bots (hibernated + awake) that may be party-bound at once.  \
	   Counted in BOTS, not parties. 0 = uncapped. Gates FORMATION only — a running   \
	   party is never dissolved, so the count decays as hunts end. */                 \
	INT (BOT_PARTY_MAX_PCT,                "botPartyMaxPct",                20)       \
	/* BOT_PARTY_INVITE_RENDEZVOUS ----------------------------------------------      \
	   Bots accept real party invites, and ONE assembly machine serves both bot-led    \
	   party hunts and human-led parties (members walk in instead of popping in).      \
	   Appended at the END of this table so no existing enumerator value shifts.       \
	   See implementation_plans/BOT_PARTY_INVITE_RENDEZVOUS.md.                        \
	                                                                                  \
	   Master switch for invite detection + acceptance. false = today's behavior       \
	   (a real player's invite to a bot is simply never answered). */                  \
	BOOL(BOT_PARTY_INVITE_ENABLE,          "botPartyInviteEnable",          false)    \
	/* Leader-side invite poll cadence. The poll is gated on a real player (or cast    \
	   viewer) being online, so it costs nothing on an empty server. */                \
	INT (BOT_PARTY_INVITE_POLL_MS,         "botPartyInvitePollMs",          1000)     \
	/* Human-like pause before the bot accepts, uniform in [min,max]. */              \
	INT (BOT_PARTY_INVITE_ACCEPT_MIN_MS,   "botPartyInviteAcceptMinMs",     1500)     \
	INT (BOT_PARTY_INVITE_ACCEPT_MAX_MS,   "botPartyInviteAcceptMaxMs",     4500)     \
	/* Max hold while the bot finishes a fight it was already in; expiry -> decline.   \
	   A bot in an autonomous party hunt declines immediately instead of holding. */   \
	INT (BOT_PARTY_INVITE_HOLD_MAX_MS,     "botPartyInviteHoldMaxMs",       30000)    \
	/* Human-led start-walking threshold (was the PARTY_FOLLOW_DIST constant).         \
	   Deliberately NOT the same quantity as PARTY_HUNT_SUPPORT_FOLLOW_DIST (3), which \
	   is the trail's arrival/retire ring — aliasing them would make direct follow     \
	   stop exactly where the trail retires. Clamped to [1, PARTY_LEASH_DIST-1]. */    \
	INT (BOT_PARTY_FOLLOW_DIST,            "botPartyFollowDist",            2)        \
	/* Assembly master switch (BOTH kinds). false = today's instant teleport           \
	   assembly, bit-identical. Independent of botPartyInviteEnable, so                \
	   invite=true + rv=false is a valid intermediate deploy stage. */                 \
	BOOL(BOT_PARTY_RV_ENABLE,              "botPartyRvEnable",              false)    \
	/* Per-member TRAVEL+WALK budget measured from TRAVELLING entry; expiry ->         \
	   teleport fallback (counted, never silent). */                                   \
	INT (BOT_PARTY_RV_MAX_MS,              "botPartyRvMaxMs",               300000)   \
	/* Per-member graceful wind-down cap. MUST stay >= LEAVING_PHASE_MAX_MS (300s) or  \
	   a graceful hunt exit gets force-torn mid-walk, defeating the point. */          \
	INT (BOT_PARTY_RV_FINISH_MAX_MS,       "botPartyRvFinishMaxMs",         300000)

// ============================================================================
// BOT_AMBIENT_ROAM tunables — bots materialise just outside a player's view and
// wander between random reachable tiles near them, across floors, dwelling at
// each stop, until the player leaves and they hibernate.
//
// FIFTH table, appended after the last one so no existing enumerator value
// shifts (see the append rule in BOT_ACTIVITY_CONFIG_KEYS). Expanded at FOUR
// sites, not three: config_enums.hpp, configmanager.cpp, AND the hand-maintained
// dump in `/cavebot botcfg` (bot_command.cpp) — a table missing from that last
// one is invisible to the only command that can verify what actually loaded,
// which is exactly how the 2026-07-31 silent config loss went unnoticed.
//
// Unlike every other bot feature here this one ships ENABLED by user decision.
// It is bounded by botRoamReserveSlots (below) rather than by a 0 default.
// ============================================================================
#define BOT_AMBIENT_ROAM_CONFIG_KEYS(INT, BOOL, STR)                                 \
	/* Master switch. false = no injection, no sessions, no cost. */                  \
	BOOL(BOT_ROAM_ENABLE,                  "botRoamEnable",                 true)     \
	/* EXTRA awake-bot slots per density ring, usable ONLY by roamers. The organic    \
	   arm of shouldGateWake subtracts roamCounts, so ordinary wakes keep their full  \
	   base limit and this is a true addition, not a redistribution: at the live      \
	   config that means inner 3+3 and mid 10+3, of which at most 3 are roamers. */   \
	INT (BOT_ROAM_RESERVE_SLOTS,           "botRoamReserveSlots",           3)        \
	/* Roamers wanted per anchor CLUSTER (clusters merge at                           \
	   botDensityAnchorClusterRadius), effective value min(this, reserveSlots).       \
	   Per-cluster and not per-anchor on purpose: three grouped players form ONE      \
	   cluster, so a per-anchor target would ask for 9 against a reserve of 3 and     \
	   guarantee 6 permanently-gated attempts. */                                     \
	INT (BOT_ROAM_TARGET_PER_CLUSTER,      "botRoamTargetPerCluster",       3)        \
	/* Global ceiling on concurrent roamers, across every cluster. */                 \
	INT (BOT_ROAM_MAX_TOTAL,               "botRoamMaxTotal",               24)       \
	/* Leg destinations are drawn from within this many tiles of the anchor. */       \
	INT (BOT_ROAM_RADIUS,                  "botRoamRadius",                 20)       \
	/* Floors above/below the anchor that destinations may sit on. */                 \
	INT (BOT_ROAM_MAX_DZ,                  "botRoamMaxDz",                  1)        \
	/* Minimum leg length, measured from the BOT (not the anchor) — the quantity      \
	   that decides whether a leg is a visible walk. MUST stay above the arrival      \
	   tolerance: the shared walk driver hard-codes maxDist 3 and POI_ARRIVAL_DIST    \
	   is 3, so anything <= 4 completes after a single step. */                       \
	INT (BOT_ROAM_MIN_LEG_DIST,            "botRoamMinLegDist",             8)        \
	/* Dwell at each stop. */                                                         \
	INT (BOT_ROAM_DWELL_MIN_MS,            "botRoamDwellMinMs",             5000)     \
	INT (BOT_ROAM_DWELL_MAX_MS,            "botRoamDwellMaxMs",             40000)    \
	/* Per-cluster cadence between injections. One injection per tick server-wide     \
	   regardless, so a burst can never stall the dispatcher. */                      \
	INT (BOT_ROAM_INJECT_INTERVAL_MS,      "botRoamInjectIntervalMs",       4000)     \
	/* Anchor distance beyond which a session ends. On release the bot is             \
	   explicitly hibernated AND teleported back to its pre-injection position.       \
	   Deliberately tighter than the Lua loop's 100-tile hibernation radius: a        \
	   roamer released at 100 would stay awake (that loop never starts hysteresis     \
	   while a player is within 100), holding a density slot it no longer uses and    \
	   making the reserve unusable. */                                                \
	INT (BOT_ROAM_RELEASE_TILES,           "botRoamReleaseTiles",           40)       \
	/* Max session length. Without it, a stationary player keeps the same few bots    \
	   orbiting indefinitely — the 100-tile rule never fires for someone standing     \
	   still — which reads as artificial. On expiry the bot hibernates and a          \
	   DIFFERENT one is recruited, so the cast rotates. */                            \
	INT (BOT_ROAM_SESSION_MAX_MS,          "botRoamSessionMaxMs",           240000)   \
	/* Accounting ledger TTL. The ledger outlives the behavioural session so a bot    \
	   that stopped roaming but is still awake keeps the slot it was granted; this    \
	   bounds that for the case where it neither hibernates nor is torn down. */      \
	INT (BOT_ROAM_LEDGER_TTL_MS,           "botRoamLedgerTtlMs",            300000)   \
	/* Cap on one monster fight before the roamer disengages. */                      \
	INT (BOT_ROAM_DEFEND_MAX_MS,           "botRoamDefendMaxMs",            90000)    \
	/* Reachable-region cache: rebuild after this long, or once the anchor has        \
	   moved this far. Move-invalidation must stay coarse (>= radius/2) or a walking  \
	   player invalidates the region faster than the TTL can amortise the flood. */   \
	INT (BOT_ROAM_REGION_TTL_MS,           "botRoamRegionTtlMs",            5000)     \
	INT (BOT_ROAM_REGION_MOVE_TILES,       "botRoamRegionMoveTiles",        10)       \
	/* Flood budget. Must exceed (2*botRoamRadius+1)^2 or LocalReach truncates the    \
	   disc silently and corners of the region vanish nondeterministically. */        \
	INT (BOT_ROAM_REGION_BUDGET,           "botRoamRegionBudget",           2048)     \
	/* Consecutive failed legs before the session gives up. MUST stay below           \
	   STUCK_THRESHOLD (5) — that ladder ends in teleportToTemple, i.e. an ambient    \
	   bot vanishing in front of the player, which is the pop-out this whole          \
	   feature exists to remove. */                                                   \
	INT (BOT_ROAM_MAX_FAIL_STREAK,         "botRoamMaxFailStreak",          3)

// ============================================================================
// BOT_CORPSE_LOOT tunables — a hunting bot opens the corpses it killed so the
// client's "this corpse can be looted" highlight goes away.
//
// SIXTH table, appended after the last one so no existing enumerator value
// shifts (see the append rule in BOT_ACTIVITY_CONFIG_KEYS). Expanded at FOUR
// sites: this header, config_enums.hpp, configmanager.cpp, and the
// hand-maintained dump in `/cavebot botcfg` (bot_command.cpp).
//
// WHY THIS EXISTS, and why the numbers below are what they are:
// Item::setID (item.cpp:788-790) strips CORPSEOWNER on every decay stage while
// Container::m_lootHighlightActive survives it, so a corpse whose next decay
// stage is still a container becomes highlighted for EVERY player, not just its
// owner. Measured over data/items/appearances.dat joined to items.xml: of 802
// first-stage corpse containers with a decayTo, 746 go publicly lit after just
// 10 SECONDS and then stay lit for the remaining 300-600s of their decay chain.
// That same 10s is the only window in which a bot can still recognise its own
// kill by CORPSEOWNER, which is why the census runs during combat and not only
// between fights — see the BOT_CORPSE_LOOT block in bot_hunt.cpp.
// ============================================================================
#define BOT_CORPSE_LOOT_CONFIG_KEYS(INT, BOOL, STR)                                  \
	/* Master switch. false = the feature costs nothing, not merely opens nothing:    \
	   every pass early-outs on this before touching a tile. */                       \
	BOOL(BOT_LOOT_OPEN_ENABLE,             "botLootOpenEnable",             false)    \
	/* Census half-width. 7 = the client viewport, NOT a smaller "near the bot"       \
	   number: the corpse drops on the MONSTER's tile (creature.cpp:705) and mages    \
	   and paladins kill at range, so a radius of 4 would silently skip most ranged   \
	   kills — which then go publicly lit per the note above. */                      \
	INT (BOT_LOOT_RADIUS,                  "botLootRadius",                 7)        \
	/* How long after a kill the WALK pass stays armed. Refreshed on every successful \
	   open, never on scan — refreshing on scan would let one unreachable corpse hold \
	   the window open forever via pick-drop churn. */                                \
	INT (BOT_LOOT_WINDOW_MS,               "botLootWindowMs",               20000)    \
	/* Census cadence. Zeroed on the kill tick so the tick after a kill always        \
	   censuses; that is what bounds adjacent-open latency to ~one tick. */           \
	INT (BOT_LOOT_SCAN_MS,                 "botLootScanMs",                 750)      \
	/* false disables the WALK pass outright (adjacent opens continue). It does NOT   \
	   mean "run the walk pass but drop every run", which would burn a pick+drop      \
	   cycle every census with nothing to show for it. */                             \
	BOOL(BOT_LOOT_WALK,                    "botLootWalk",                   true)     \
	/* In a team hunt of bots only, every bot opens bodies, the closest free     \
	   one each. false = only the leader does. */                                      \
	BOOL(BOT_LOOT_TEAM,                    "botLootTeam",                   true)     \
	/* Per-corpse walk budget. Deliberately short: goTo costs up to 3 A* searches on  \
	   failure and an unreachable target fails EVERY tick, which is the exact shape   \
	   of the 5733ms dispatcher stall documented at bot_nav.cpp:488-505. */           \
	INT (BOT_LOOT_MAX_WALK_MS,             "botLootMaxWalkMs",              4000)     \
	/* Human pause before the corpse opens. Without it an EK's corpses unsparkle the  \
	   instant they hit the ground, which reads as a script on cast. */               \
	INT (BOT_LOOT_DELAY_MIN_MS,            "botLootDelayMinMs",             300)      \
	INT (BOT_LOOT_DELAY_MAX_MS,            "botLootDelayMaxMs",             800)      \
	/* Also open OWNERLESS highlighted corpses (owner already stripped by decay), but \
	   ONLY when no real player is on screen. This is the only setting that actually  \
	   keeps a hunting ground clean — own-kill claims alone still leak every corpse    \
	   the bot could not reach inside the 10s window. The on-screen guard is what     \
	   stops a bot unsparkling the corpses of a human sharing the spawn. Set false    \
	   for strictly-own-kills behaviour. */                                           \
	BOOL(BOT_LOOT_PUBLIC_CLEANUP,          "botLootPublicCleanup",          true)

// ============================================================================
// BOT_ACTIVITY_PCT — the two percentage tables that decide what a bot does next.
//
// THE RULE: each table sums to 100, and each number is a real percentage. Nothing
// here is a "relative weight" any more, and nothing is a residual tail.
//
// This replaces five keys that lied. botRerollWeightTravel advertised 25, was read
// into a variable that was never used, and delivered a 15% residual while the bots
// actually travelled 46.5% of the time -- three different numbers for one behaviour.
// The four botRerollWeight* keys and the seven botPoiWeight* keys are DELETED, not
// aliased: a silently-ignored legacy key is exactly how that one survived for months.
//
// TABLE A (activity) is the top-level roll. TABLE B (POI destination) runs only when
// A picks POI, so a row's real share is A.poi% x B.row%. Do NOT write those products
// into comments here -- they go stale the moment either table is edited, which is the
// failure mode the old pool-arithmetic comments demonstrated. Run `/cavebot activity`.
//
// FAILURE SEMANTICS (this is what makes the numbers true): a bin whose attempt fails,
// or which is ineligible for this bot right now, becomes a SHORT DWELL and the bot
// re-rolls fresh. Failures never silently donate their share to another bin. HUNT and
// PARTY are both stock-limited -- 221 hunt scripts held 2-3h for 500 bots, and a party
// cap of botPartyMaxPct x population -- so their attempts genuinely do fail, routinely.
// That is visible as dwell time and in `/cavebot activity`, not as a hidden bias.
//
// Retuning any VALUE here is free: edit config.lua then `/cavebot _global reloadconfig`.
// Only adding or renaming a KEY needs a full rebuild.
// ============================================================================
#define BOT_ACTIVITY_PCT_CONFIG_KEYS(INT, BOOL, STR)                                 \
	/* ---- TABLE A: which ACTIVITY to start. MUST SUM TO 100. ---- */                              \
	/* Stand around where it is. Also the fallback every failed attempt lands in. */ \
	INT (BOT_ACTIVITY_DWELL,                    "botActivityDwell",                   12)       \
	/* Walk to a point of interest in town -- then TABLE B picks which one. */       \
	INT (BOT_ACTIVITY_POI,                      "botActivityPoi",                     30)       \
	/* Start a solo hunt. Capped by the 221-script pool, so some attempts fail. */   \
	INT (BOT_ACTIVITY_HUNT,                     "botActivityHunt",                    10)       \
	/* Try to FORM a party hunt. Deliberately small: parties run 2-3h and occupy     \
	   botPartyMaxPct of the population, so the cap only absorbs ~10 new formations  \
	   an hour. A bigger number here does not make more parties -- it just makes     \
	   more refused attempts, which become dwell. Raise botPartyMaxPct instead if    \
	   you want more parties, but note that uncapping once put 448 of 500 bots into  \
	   parties and starved solo hunting. */                                          \
	INT (BOT_ACTIVITY_PARTY,                    "botActivityParty",                   2)        \
	/* Travel to another town (boat/carpet), or a city walk -- see                   \
	   botTravelCityWalkPct for the split between them. */                           \
	INT (BOT_ACTIVITY_TRAVEL,                   "botActivityTravel",                  46)       \
	/* ---- TABLE B: POI destination. MUST SUM TO 100. ---- */                       \
	/* Rolled over whatever the bot's CURRENT TOWN actually has, so these are shares  \
	   of the available candidates, not of all nine rows. Coverage is uneven and no   \
	   number can change that: 19 towns have a depot and a temple, 14 have an         \
	   adventurer's stone, 9 have a boat, and exactly ONE has a shop. A hibernated    \
	   bot additionally cannot reach npc/water/house/rewardShrine/imbuingShrine (all  \
	   awake-only), so its table is the other six rows. NOTE: the two shrine rows are \
	   declared in BOT_SHRINE_CONFIG_KEYS at the BOTTOM of this file, not here, for   \
	   the ordinal-safety reason explained there -- but they ARE TABLE B rows and are \
	   part of its sum-to-100. `/cavebot activity` reports both populations. */       \
	INT (BOT_POI_DEPOT,                    "botPoiDepot",                   22)       \
	INT (BOT_POI_DEPOT_OUTSIDE,            "botPoiDepotOutside",            11)       \
	INT (BOT_POI_TEMPLE,                   "botPoiTemple",                  5)        \
	INT (BOT_POI_BOAT,                     "botPoiBoat",                    11)       \
	INT (BOT_POI_SHOP,                     "botPoiShop",                    5)        \
	INT (BOT_POI_NPC,                      "botPoiNpc",                     13)       \
	INT (BOT_POI_WATER,                    "botPoiWater",                   14)       \
	INT (BOT_POI_HOUSE,                    "botPoiHouse",                   13)       \
	INT (BOT_POI_ADV_STONE,                "botPoiAdvStone",                6)        \
	/* ---- Cadence + the rolls that used to be hardcoded ---- */                    \
	/* How often an idle bot samples TABLE A. The single biggest lever in this        \
	   section: it scales every activity's absolute rate at once. */                  \
	INT (BOT_ACTIVITY_REROLL_COOLDOWN_SEC,      "botActivityRerollCooldownSec",       30)       \
	/* Length of the fallback dwell after a failed or ineligible attempt. Kept        \
	   SHORT and separate from botDwellRerollMin/MaxSec (which is a CHOSEN dwell):    \
	   a saturated party cap would otherwise convert its share into minutes of        \
	   standing still instead of seconds. */                                          \
	INT (BOT_ACTIVITY_FALLBACK_DWELL_MIN_SEC,   "botActivityFallbackDwellMinSec",     30)       \
	INT (BOT_ACTIVITY_FALLBACK_DWELL_MAX_SEC,   "botActivityFallbackDwellMaxSec",     90)       \
	/* Of TRAVEL rolls, how many are a walking city route rather than a boat. NOTE:   \
	   structurally inert for HIBERNATED bots -- tryStartCityWalk needs a live Player \
	   and returns false without one -- so the realised rate across the whole         \
	   population is far below this number. Measured 0.4% at 30. */                   \
	INT (BOT_TRAVEL_CITY_WALK_PCT,         "botTravelCityWalkPct",          30)       \
	/* Where a bot walks when it LANDS in a destination town. A WEIGHT WALK, not four \
	   independent gates: the four are summed and one bucket is drawn, so they behave \
	   as percentages when they SUM TO 100 and degrade proportionally when they do    \
	   not. Depot=100 with the rest 0 reproduces the pre-feature behaviour exactly.    \
	   All four 0 falls back to depot rather than dividing by zero.                   \
	   THE REALISED SPLIT IS DEPOT-HEAVIER THAN CONFIGURED, and that is data, not a    \
	   bug: shops are authored in only 9 of the 18 towns (and non-core POIs in the     \
	   same 9), so a shop/other roll in Farmine, Roshamuul, Rathleton, Krailos,        \
	   Issavi, Feyrist, Ab'Dendriel, Carlin or Kazordoon has nothing to resolve to     \
	   and falls through to depot. Hunt-bound and party-assembly bots are forced to    \
	   depot regardless -- see pickTravelArrivalTarget. */                            \
	INT (BOT_TRAVEL_ARRIVE_DEPOT_PCT,      "botTravelArriveDepotPct",       55)       \
	INT (BOT_TRAVEL_ARRIVE_TEMPLE_PCT,     "botTravelArriveTemplePct",      20)       \
	INT (BOT_TRAVEL_ARRIVE_SHOP_PCT,       "botTravelArriveShopPct",        20)       \
	INT (BOT_TRAVEL_ARRIVE_OTHER_PCT,      "botTravelArriveOtherPct",        5)       \
	/* After resupplying, chance to go straight back out on another hunt instead of   \
	   returning to TABLE A. Applies at BOTH live resupply sites. The virtual         \
	   (hibernated) path has no such roll -- it always returns to TABLE A. */         \
	INT (BOT_RESUPPLY_REHUNT_PCT,          "botResupplyRehuntPct",          50)       \
	/* On arriving at a depot, chance to walk to the locker rather than mill about    \
	   outside. Applies at both depot-arrival sites. */                               \
	/* ---- TABLE C: what to do once INSIDE a house. MUST SUM TO 100. ---- */              \
	/* TABLE B's botPoiHouse only gets the bot through the door; this decides what it does \
	   in there. Rolled over what the house ACTUALLY HAS -- most houses have no training   \
	   dummy and no hireling -- so a row's realised share differs from its number in the   \
	   same way TABLE B's does. Plain idle is always available, so the roll never comes up \
	   empty. This replaces botHouseSubActivityPct, which was a single "do something?"     \
	   dial followed by a hardcoded UNIFORM pick between hireling/dummy/locker -- there was\
	   no way to prefer one over another. Idle is simply its own row now. */               \
	INT (BOT_HOUSE_IDLE,                   "botHouseIdle",                  30)       \
	INT (BOT_HOUSE_HIRELING,               "botHouseHireling",              23)       \
	INT (BOT_HOUSE_DUMMY,                  "botHouseDummy",                 23)       \
	INT (BOT_HOUSE_LOCKER,                 "botHouseLocker",                24)       \
	INT (BOT_DEPOT_LOCKER_PCT,             "botDepotLockerPct",             40)

// ============================================================================
// BOT_LURE_KITE tunables — two hunt-combat behaviours that share one table.
//
// LURE: a bot whose hunt script sets `min_monsters` walks its patrol HOLDING FIRE
// while monsters aggro and trail it, then engages the whole pack at once. This is
// what a real player does at a spawn; the previous behaviour was to stop and kill
// the first thing that came into range, forever.
//
// KITE: a keep-distance bot that has backed as far as it can (cornered, or stopped
// by the 15-tile waypoint drift cap) used to STAND STILL and tank. It now retraces
// the patrol waypoints it already walked — known-walkable ground — ping-ponging over
// that stretch until the pack dies.
//
// Both default OFF, per the table-wide rule above. Data ALSO gates lure: with no
// `min_monsters` column in hunt_scripts.csv, and no party hunt, nothing arms even
// with botLureEnable=true.
//
// APPEND-ONLY, and this table is expanded LAST among the BOT_* tables: the
// hot-reloaded libbot_engine.so reads every bot key by ORDINAL, so inserting a key
// above an existing one silently misreads all of them on any binary/.so skew.
// ============================================================================
#define BOT_LURE_KITE_CONFIG_KEYS(INT, BOOL, STR)                                    \
	/* --- Lure --- */                                                                \
	BOOL(BOT_LURE_ENABLE,                  "botLureEnable",                 false)    \
	/* Level gate of a script's own pack size: level >= script min_level * this / 100. \
	   With min_level 0 that size never applies outside a party — otherwise a level-8  \
	   bot would lure a dragon spawn. Below the gate: botLureDefaultMin. */            \
	INT (BOT_LURE_LEVEL_FACTOR_PCT,        "botLureLevelFactorPct",         130)      \
	/* A party hunt lures regardless of level or of the script's min_monsters. */     \
	BOOL(BOT_LURE_PARTY_ALWAYS,            "botLurePartyAlways",            true)     \
	/* Pack size used for a party hunt whose script has min_monsters = 0. Without      \
	   this the party rule is dead code at ship defaults (every script is 0). */       \
	INT (BOT_LURE_PARTY_DEFAULT_MIN,       "botLurePartyDefaultMin",        3)        \
	/* Census radius. CLAMPED to MONSTER_SCAN_RADIUS (10) at load: the census reads    \
	   the spectator cache, which cannot see farther, so a larger value would          \
	   silently undercount rather than widen the net. */                               \
	INT (BOT_LURE_RADIUS,                  "botLureRadius",                 7)        \
	/* Hard ceiling on pack size, so a data typo cannot ask for 50 monsters. */       \
	INT (BOT_LURE_MAX_PACK,                "botLureMaxPack",                12)       \
	/* Pace: stand still to let the TAIL of the pack catch up. Never applied while     \
	   anything is close (see botLureContactMs) — walking IS the spacing. */          \
	INT (BOT_LURE_PACE_DIST,               "botLurePaceDist",               6)        \
	INT (BOT_LURE_PACE_MAX_MS,             "botLurePaceMaxMs",              4000)     \
	/* Absolute lure duration before engaging with whatever has gathered. Also the     \
	   bound on the hunt-end lure hold. */                                            \
	INT (BOT_LURE_MAX_MS,                  "botLureMaxMs",                  60000)    \
	/* Engage immediately below this HP%. Keep-distance retreat is structurally OFF    \
	   while luring (no target => chaseTarget never runs), so this is the main         \
	   survival valve. */                                                             \
	INT (BOT_LURE_HP_FLOOR_PCT,            "botLureHpFloorPct",             70)       \
	/* No net movement for this long while luring = something is body-blocking a       \
	   corridor; engage so the normal blocking-monster path can clear it. */          \
	INT (BOT_LURE_BLOCKED_MS,              "botLureBlockedMs",              3000)     \
	/* Sustained melee contact (or a support in contact) before engaging. */          \
	INT (BOT_LURE_CONTACT_MS,              "botLureContactMs",              1500)     \
	/* Pack shrinking below its peak for this long = we are shedding aggro; take       \
	   what we have rather than lure an emptying screen forever. */                   \
	INT (BOT_LURE_DECAY_MS,                "botLureDecayMs",                6000)     \
	/* --- Kite-backtrack --- */                                                      \
	BOOL(BOT_KITE_BACKTRACK_ENABLE,        "botKiteBacktrackEnable",        false)    \
	/* How many already-walked patrol waypoints the ping-pong window may span. */     \
	INT (BOT_KITE_DEPTH_WPS,               "botKiteDepthWps",               6)        \
	INT (BOT_KITE_MAX_SPAN_TILES,          "botKiteMaxSpanTiles",           30)       \
	/* Direction reversals before giving up and standing to fight. */                 \
	INT (BOT_KITE_MAX_LEGS,                "botKiteMaxLegs",                6)        \
	INT (BOT_KITE_MAX_MS,                  "botKiteMaxMs",                  45000)    \
	/* Set ONLY on a give-up exit, never on a threat-gone exit. While kiting, both     \
	   target-abandonment checks in scanAndAttackMonster are suppressed; without a     \
	   cooldown a give-up could re-arm on the very next tick and starve them forever,  \
	   leaving only the 5400s/12600s safety ceiling as a bound. */                     \
	INT (BOT_KITE_COOLDOWN_MS,             "botKiteCooldownMs",             12000)

// ============================================================================
// BOT_SHRINE_IDLE — bots walk to a reward / imbuing shrine and idle facing it.
//
// This table is its OWN table, expanded LAST (after BOT_LURE_KITE_CONFIG_KEYS) in both
// config_enums.hpp and configmanager.cpp, and that placement is the whole point rather than
// tidiness. The eight BOT_* tables expand IN SEQUENCE into one enum, and the hot-reloaded
// libbot_engine.so reads bot keys BY ORDINAL — so appending these to, say, the fishing table
// would silently shift every key in the six tables after it, and push the tail of the enum past
// MAGIC_ENUM_RANGE_MAX (500, src/pch.hpp), beyond which a key drops out of Lua's `configKeys`
// registration with no diagnostic at all. Appending here shifts nothing that a .so reads.
//
// Discovery is a RUNTIME SCAN (findNearbyShrines, bot_waypoint.cpp), memoized per town for the
// life of the engine — there is no index, no cache file and no ZCACHE_VERSION involvement, so
// none of these keys can be made stale by a warm cache.
//
// botShrineVisitPct ships at 0 and that is structural, not shy: `pct > 0` short-circuits the
// entire sampling block, and uniform_random(1,100) starts at 1 so `<= 0` is unreachable rather
// than merely improbable. At 0 the feature costs nothing at all. Same discipline as botFishPct.
// The SHARE, once eligible, is botPoiRewardShrine / botPoiImbuingShrine in TABLE B.
// ============================================================================
#define BOT_SHRINE_CONFIG_KEYS(INT, BOOL, STR)                                       \
	/* Eligibility only (0 = off, non-zero = on). ONE roll gates BOTH kinds, so at    \
	   25 both candidates are offered in the same 25% of rerolls rather than          \
	   independently; TABLE B still decides the split between them. */                \
	INT (BOT_SHRINE_VISIT_PCT,             "botShrineVisitPct",             0)        \
	/* How many bots may hold a stand tile at ONE shrine at once. A town has about    \
	   one shrine of each kind, so without a cap every eligible bot converges on the  \
	   same tile-ring and a player walking in finds a halo around the depot. */       \
	INT (BOT_SHRINE_MAX_OCCUPANTS,         "botShrineMaxOccupants",         2)        \
	/* How long the bot stands there looking at it. */                                \
	INT (BOT_SHRINE_IDLE_MIN_SEC,          "botShrineIdleMinSec",           60)       \
	INT (BOT_SHRINE_IDLE_MAX_SEC,          "botShrineIdleMaxSec",           240)      \
	/* Deadline for closing the last tiles onto the reserved tile once the bot is     \
	   adjacent to it. Mirrors botHouseSettleSec; on expiry the visit ends rather     \
	   than pretending the bot arrived somewhere it did not. */                       \
	INT (BOT_SHRINE_SETTLE_SEC,            "botShrineSettleSec",            45)       \
	/* ---- These two are TABLE B rows (POI destination share, see                     \
	   BOT_ACTIVITY_PCT_CONFIG_KEYS above) and are validated as part of TABLE B's      \
	   sum-to-100. They live HERE rather than beside the other nine for one reason:    \
	   BOT_ACTIVITY_PCT_CONFIG_KEYS is expanded BEFORE BOT_LURE_KITE_CONFIG_KEYS, so   \
	   appending to it would shift every lure/kite ordinal, and the .so reads bot keys \
	   by ordinal. Grouping by ordinal-safety beats grouping by topic here; the        \
	   comment is the compensation. Both default to 0, which keeps the nine original   \
	   rows summing to 100 and the feature inert until config.lua says otherwise. */   \
	INT (BOT_POI_REWARD_SHRINE,            "botPoiRewardShrine",            0)        \
	INT (BOT_POI_IMBUING_SHRINE,           "botPoiImbuingShrine",           0)       \
	/* TABLE C row (what to do INSIDE a house), here for the same ordinal-safety     \
	   reason as the two above. House shrines are the ONLY way a bot reaches a       \
	   store-bought shrine: the shrine POI deliberately skips house tiles,           \
	   because a shrine walk owns none of the door handling, tile claims,            \
	   occupancy cap or exit planner that a house visit does. */                     \
	INT (BOT_HOUSE_SHRINE,                 "botHouseShrine",                15)

// ============================================================================
// BOT_TEST_HARNESS Phase 2 — server-truth audit stream (NDJSON, epoch-ms).
//
// Read by the MAIN-BINARY sink (src/creatures/players/bot/bot_audit_sink.cpp), not by the
// engine's hot path: the engine only polls the sink's generation counter once per tick and
// caches a kind bitmask, so every hook costs one load-and-test while this is off.
//
// Expanded at the very END of ConfigKey_t (after FORCE_LOGOUT_ON_CONNECTION_LOSS), which
// shifts no existing ordinal at all — neither a BOT_* key the .so reads nor a core key. The
// ordinals are past MAGIC_ENUM_RANGE_MAX, so these keys are C++-only (not in Lua configKeys),
// like FORCE_LOGOUT_ON_CONNECTION_LOSS.
//
// config.lua holds the DEFAULTS only. `/cavebot audit on|off|watch|kinds` changes them at
// runtime in memory (they survive `/cavebot reload`, reset on restart); `/cavebot audit config`
// re-applies these keys after a `/cavebot reloadconfig`.
// ============================================================================
#define BOT_AUDIT_CONFIG_KEYS(INT, BOOL, STR)                                        \
	/* What the bots print: trace, debug, info, warning, error or off (bot_log.hpp).      \
	   debug = every step of every bot. /reload config applies a change. */            \
	STR (PLAYERBOTS_LOG_LEVEL,             "playerbotsLogLevel",            "info")   \
	/* Commands typed into the server's own console: auto, on or off                   \
	   (server_console.hpp). Read once, at the start. */                              \
	STR (CONSOLE_COMMANDS,                 "consoleCommands",               "auto")   \
	/* Master switch. OFF by default: nothing is written and every hook is one load. */ \
	BOOL(BOT_AUDIT_ENABLED,                "botAuditEnabled",               false)    \
	/* Relative paths resolve against canary's working directory; the parent          \
	   directory is created on first write. */                                        \
	STR (BOT_AUDIT_PATH,                   "botAuditPath",                  "logs/bot_audit.ndjson") \
	/* Comma list of kinds, or "all": probe,state,wake,hib,walkpause,path,pathout,     \
	   decide,cmd,census. */                                                          \
	STR (BOT_AUDIT_KINDS,                  "botAuditKinds",                 "all")    \
	/* Comma list of bot names whose per-bot kinds are recorded ("" = none). "*" =      \
	   every bot for the LOW-RATE kinds only (wake,hib,state,decide, pathout            \
	   osc/stuck/abandoned); probe/path/walkpause/pathout-arrived need explicit names.  \
	   census and cmd are global and ignore this list. */                              \
	STR (BOT_AUDIT_WATCH,                  "botAuditWatch",                 "")       \
	/* Rotation cap: past this the file moves to <path>.1 (one generation kept), so    \
	   disk use is bounded at ~2x this value. */                                       \
	INT (BOT_AUDIT_MAX_MB,                 "botAuditMaxMb",                 32)       \
	/* Per-watched-bot snapshot cadence. */                                           \
	INT (BOT_AUDIT_PROBE_MS,               "botAuditProbeMs",               500)      \
	/* Whole-population aggregate cadence (all bots, hibernated included). */         \
	INT (BOT_AUDIT_CENSUS_SEC,             "botAuditCensusSec",             10)

// ============================================================================
// BOT_PVP_SANITY (#123) — keep bot PvP proportionate to the threat.
//
// Expanded at the very END of ConfigKey_t (after BOT_AUDIT_CONFIG_KEYS), so no existing ordinal
// moves — neither a BOT_* key the .so reads nor a core key. Like BOT_AUDIT these ordinals are past
// MAGIC_ENUM_RANGE_MAX, so the keys are C++-only (not in Lua configKeys). Needs a FULL rebuild.
//
// The gang raid ("[GANG] formed RAID") summons botGangMinSize attackers onto one exposed victim.
// The 2026-11-18 baseline saw a 5-bot raid form on a LEVEL-8 white-skulled harness character.
// Two independent gates, both checked before anything is committed:
// ============================================================================
#define BOT_PVP_SANITY_CONFIG_KEYS(INT, BOOL, STR)                                   \
	/* A victim below this level never draws a raid (0 = no floor). Checked in      \
	   victim selection, before the odds roll, so it costs nothing. */               \
	INT (BOT_GANG_MIN_VICTIM_LEVEL,        "botGangMinVictimLevel",         50)       \
	/* No raid when the strongest seated attacker already outlevels the victim by    \
	   this factor or more (0 = off). One such bot alone is the Combat Decision      \
	   spec's "outleveling" case, so five of them is not a fight. Logged as          \
	   "[GANG] declined RAID ... reason=outleveled". */                              \
	INT (BOT_GANG_MAX_LEVEL_RATIO,         "botGangMaxLevelRatio",          4)          \
	BOT_RANDOM_PK_LEVEL_KEY(INT) /* defined at the bottom of this file */

// ============================================================================
// BOT_CAMERA (#153, cast C1): the bot camera next to upstream's native livestream.
//
// Expanded at the very END of ConfigKey_t (after BOT_PVP_SANITY_CONFIG_KEYS), so no existing
// ordinal moves. Read by the main binary only (and ALLOW_PLAYER_CAST by Lua). Needs a FULL rebuild.
// ============================================================================
#define BOT_CAMERA_CONFIG_KEYS(INT, BOOL, STR)                                    \
	/* A/B switch for the 15.25 camera bootstrap. false (default): our hand-rolled   \
	   sendCastViewerInit. true: upstream's livestream client swap -- the bot's      \
	   client pointer is briefly set to the camera and sendAddCreature(isLogin) runs \
	   the full 15.25 login sequence. Keep whichever survives P5 (V7). */            \
	BOOL(BOT_CAMERA_UPSTREAM_BOOTSTRAP,   "botCameraUpstreamBootstrap",  false)   \
	/* #163: human players may use OUR /cast (true) or not (false, default: they use \
	   nobody else casts). Bots keep the camera either way. Appended LAST, so no \
	   existing ordinal moves (#154); Lua (cast.lua) reads it through the by-name     \
	   registration. Also read by player.cpp, protocollogin.cpp, protocolgame.cpp. */ \
	BOOL(ALLOW_PLAYER_CAST,               "allowPlayerCast",             false)

// ============================================================================
// #87 sparring (batch 7 combat, bot_spar.cpp). Expanded at the very END of ConfigKey_t
// (after BOT_CAMERA_CONFIG_KEYS), so no existing ordinal moves. Needs a FULL rebuild.
// ============================================================================
#define BOT_SPAR_CONFIG_KEYS(INT, BOOL, STR)                                     \
	/* #87 sparring (bot_spar.cpp): two awake bots of a similar level outside a      \
	   depot party up, fight to 30 % HP, heal each other, disband. [SPAR] lines. */   \
	BOOL(BOT_SPAR_ENABLE,                  "botSparEnable",                 true)     \
	/* Most pairs sparring at once (live; the virtual twin has its own equal cap). */ \
	INT (BOT_SPAR_MAX_PAIRS,               "botSparMaxPairs",               1)        \
	/* Chance per 60 s pairing scan of an eligible bot near a depot. */              \
	INT (BOT_SPAR_CHANCE_PCT,              "botSparChancePct",              3)        \
	/* Levels within this % of the higher one may pair. */                          \
	INT (BOT_SPAR_LEVEL_BAND_PCT,          "botSparLevelBandPct",           20)       \
	/* A bot that just sparred waits this long before the next spar. */             \
	INT (BOT_SPAR_COOLDOWN_SEC,            "botSparCooldownSec",            900)      \
	/* The same two bots do not spar again for this long. */                        \
	INT (BOT_SPAR_REMATCH_SEC,             "botSparRematchSec",             3600)     \
	/* csv of town names that spar ("" = every town with a depot POI). */           \
	STR (BOT_SPAR_TOWNS,                   "botSparTowns",                  "")

// ============================================================================
// #102 realism (batch 7): bed sleep (#27) and disguised rescue teleports (#104).
// Expanded at the very END of ConfigKey_t (after BOT_CAMERA_CONFIG_KEYS), so no existing ordinal
// moves. Read by the .so through livenessCfg_ (bot_poi.cpp). Needs a FULL rebuild.
// ============================================================================
#define BOT_REALISM_CONFIG_KEYS(INT, BOOL, STR)                                   \
	/* #27: % of house visits that end with the bot going to bed when its floor   \
	   has a free, complete bed: it lies down (stock BedItem::sleep, bot branch)  \
	   and hibernates on it, the bed shows it as the sleeper, and it wakes on the \
	   bed after botBedSleepMinSec..MaxSec. 0 = never. */                         \
	INT (BOT_BED_SLEEP_PCT,                "botBedSleepPct",                10)       \
	INT (BOT_BED_SLEEP_MIN_SEC,            "botBedSleepMinSec",             900)      \
	INT (BOT_BED_SLEEP_MAX_SEC,            "botBedSleepMaxSec",             3600)     \
	/* #104: a rescue teleport (teleport home, to a patrol start, party catch-up)  \
	   never happens in sight of a real player or cast viewer: the bot walks out   \
	   of view first, or lands off-screen near the destination. Past              \
	   botRescueMaxDeferSec it teleports anyway, dressed as a teleport scroll. */  \
	BOOL(BOT_RESCUE_DISGUISE,              "botRescueDisguise",             true)     \
	INT (BOT_RESCUE_MAX_DEFER_SEC,         "botRescueMaxDeferSec",          90)

// ============================================================================
// Batch 7 "learning" keys (#30 passive spawn auto-claim, #96 learned danger zones).
// Expanded at the very END of ConfigKey_t (after BOT_CAMERA_CONFIG_KEYS), so no existing
// ordinal moves. Read by the .so (bot_learning.cpp). Needs a FULL rebuild.
// ============================================================================
#define BOT_LEARNING_CONFIG_KEYS(INT, BOOL, STR)                                     \
	/* #30: OFF since 2026-11-23: claims are explicit-only (/cavebot claim) */          \
	BOOL(BOT_SPAWN_AUTOCLAIM_ENABLE,       "botSpawnAutoClaimEnable",       false)      \
	/* #30: seconds inside the area before the claim (fighting there: 20 s) */          \
	INT (BOT_SPAWN_AUTOCLAIM_DWELL_SEC,    "botSpawnAutoClaimDwellSec",     60)         \
	/* #30: no move and no attack for this long releases the claim */                   \
	INT (BOT_SPAWN_AUTOCLAIM_IDLE_SEC,     "botSpawnAutoClaimIdleSec",      180)        \
	/* #30: seconds out of the area before the claim releases */                        \
	INT (BOT_SPAWN_AUTOCLAIM_LEAVE_SEC,    "botSpawnAutoClaimLeaveSec",     60)         \
	/* #96: record + honour learned hunt-danger zones */                                \
	BOOL(BOT_DANGER_ZONES_ENABLE,          "botDangerZonesEnable",          true)       \
	/* #96: HP% at or below which a hunting bot records a near-death */                 \
	INT (BOT_DANGER_NEAR_DEATH_PCT,        "botDangerNearDeathPct",         20)      \
	/* #187: awake bots refill mana only by potions (no instant full refills) */     \
	BOOL(BOT_MANA_POTION_ENABLE,           "botManaPotionEnable",           true)    \
	/* #187: sorcerers/druids/paladins drink a mana potion below this mana % */      \
	INT (BOT_MANA_POTION_PCT,              "botManaPotionPct",              70)      \
	/* #187: knights drink a mana potion below this mana % */                        \
	INT (BOT_KNIGHT_MANA_POTION_PCT,       "botKnightManaPotionPct",        60)      \
	/* #187: knights drink a health potion below this HP % (before mana) */          \
	INT (BOT_KNIGHT_HEALTH_POTION_PCT,     "botKnightHealthPotionPct",      60)      \
	/* #187: paladins drink a spirit potion (not mana) when HP is also below this % */ \
	INT (BOT_SPIRIT_POTION_HP_PCT,         "botSpiritPotionHpPct",          70)      \
	/* #187: random extra delay (ms) on top of the potion exhaust, per drink */      \
	INT (BOT_POTION_JITTER_MS,             "botPotionJitterMs",             400)     \
	/* #187: seconds between empty-flask drops (0 = never drop) */                   \
	INT (BOT_FLASK_DROP_INTERVAL_SEC,      "botFlaskDropIntervalSec",       60)      \
	/* #187: empties a bot must carry before a drop is worth it */                   \
	INT (BOT_FLASK_DROP_MIN_COUNT,         "botFlaskDropMinCount",          3)       \
	/* #187: on wake a hibernated bot regains mana as if this many sec fill it 0->100 */ \
	INT (BOT_WAKE_MANA_FULL_SEC,           "botWakeManaFullSec",            180)     \
	/* #187: log [BOT_POTION] for every bot (default: only cast-watched / verbose) */ \
	BOOL(BOT_POTION_LOG_ALL,               "botPotionLogAll",               false)   \
	/* #187: attack spells keep this % of the mana pool (0 = none, owner 2026-12-09) */ \
	INT (BOT_ATTACK_MANA_RESERVE_PCT,     "botAttackManaReservePct",       0)       \
	/* ultimate AoE (cooldown >= 40 s): PvE cast needs this many monsters in its area */ \
	INT (BOT_ULT_AOE_MIN_MONSTERS,         "botUltAoeMinMonsters",          3)       \
	/* knight mana (#187 follow-up): exura ico/med ico from this HP % (others: 75) */ \
	INT (BOT_KNIGHT_HEAL_SPELL_PCT,        "botKnightHealSpellPct",         88)      \
	/* knights: attack spells and exeta res keep this % of the mana pool (0 = none) */ \
	INT (BOT_KNIGHT_ATTACK_MANA_RESERVE_PCT, "botKnightAttackManaReservePct", 0)     \
	/* knights: between botKnightHealthPotionPct and this HP %, a health potion only */ \
	/* when the heal spell is unaffordable (mana < 2x its cost) */                   \
	INT (BOT_KNIGHT_HEALTH_POTION_NO_SPELL_PCT, "botKnightHealthPotionNoSpellPct", 85) \
	/* #515 r3 knights: mana below this % (HP >= botKnightManaFloorMinHpPct): the mana */ \
	/* potion wins the shared exhaust, so exura med ico never runs dry */          \
	INT (BOT_KNIGHT_MANA_FLOOR_PCT,        "botKnightManaFloorPct",         30)      \
	INT (BOT_KNIGHT_MANA_FLOOR_MIN_HP_PCT, "botKnightManaFloorMinHpPct",    35)      \
	/* #197: forge Momentum/Transcendence procs fire for bots (Player::onThink bot block) */ \
	BOOL(BOT_FORGE_PROCS,                  "botForgeProcs",                 true)    \
	/* #197: autonomous party hunts recruit a monk as a 5th member */               \
	BOOL(BOT_PARTY_MONK_ENABLE,            "botPartyMonkEnable",            true)    \
	/* #197: log [MONK] rotation lines for every monk (default: cast-watched/verbose) */ \
	BOOL(BOT_MONK_LOG_ALL,                 "botMonkLogAll",                 false)   \
	/* #508 party team gate: a party that qualifies for a hunt only through the     \
	   leader's level tolerance (a member below the script's min_level) needs at     \
	   least this many members (leader included), every one at >= this % of the     \
	   script's min_level. Parties whose members all meet min_level are unaffected. */ \
	INT (BOT_PARTY_TEAM_MIN_LEVEL_PCT,     "botPartyTeamMinLevelPct",       48)      \
	INT (BOT_PARTY_TEAM_MIN_MEMBERS,       "botPartyTeamMinMembers",        4)

// ============================================================================
// #198 movement realism. Expanded at the very END of ConfigKey_t (after BOT_LEARNING_CONFIG_KEYS),
// so no existing ordinal moves. Read by the .so through moveCfg() (bot_movement.cpp). Needs a FULL
// rebuild. Everything here acts only on a bot that is WATCHED (a real player on its screen, or a
// cast viewer); unwatched, hibernated and virtual bots walk exactly as before. Every *_PCT is a
// per-event chance, scaled per bot by a personality trait (0.5x .. 1.5x): walkBias for the path
// rolls, fidgetiness for the hesitation / facing / place-pause rolls.
// ============================================================================
#define BOT_MOVEMENT_CONFIG_KEYS(INT, BOOL, STR)                                    \
	/* Path shape for watched bots: a turn cost, a Manhattan heuristic and smooth     \
	   per-walk noise in the path kernel, so open ground is crossed in an L or a Z   \
	   instead of an E-S-E-S staircase. false = the pre-#198 kernel everywhere. */   \
	BOOL(BOT_MOVE_SHAPE_ENABLE,            "botMoveShapeEnable",            true)     \
	INT (BOT_MOVE_TURN_COST_90,            "botMoveTurnCost90",             6)        \
	INT (BOT_MOVE_TURN_COST_45,            "botMoveTurnCost45",             2)        \
	/* heuristic in % of the Manhattan bound (100..200; higher = greedier search) */ \
	INT (BOT_MOVE_HEURISTIC_PCT,           "botMoveHeuristicPct",           125)      \
	/* smooth noise: amplitude 0..10 (cost units, a straight step is 10), lattice    \
	   scale in tiles, and the share of it that is the bot's fixed "habit" field     \
	   (the rest is re-rolled per walk, so a bot walks about the same way each time,  \
	   not tile for tile) */                                                          \
	INT (BOT_MOVE_NOISE_AMP,               "botMoveNoiseAmp",               7)        \
	INT (BOT_MOVE_NOISE_SCALE,             "botMoveNoiseScale",             6)        \
	INT (BOT_MOVE_NOISE_HABIT_PCT,         "botMoveNoiseHabitPct",          30)       \
	/* % of walks that take diagonal shortcuts (the diagonal's extra cost drops from  \
	   25 to botMoveDiagonalCost for that walk) */                                    \
	INT (BOT_MOVE_DIAGONAL_PCT,            "botMoveDiagonalPct",            25)       \
	INT (BOT_MOVE_DIAGONAL_COST,           "botMoveDiagonalCost",           18)       \
	/* % of walks that keep a tile off walls and inside corners (cost per blocked     \
	   neighbour tile, capped). #210: every other watched walk pays the Low cost:     \
	   the turn cost alone holds a straight run along a wall (botnavsim, 306          \
	   Thais routes: 48.5 % avoidable wall contact without it, 44.3 % stock) */       \
	INT (BOT_MOVE_WALL_OFFSET_PCT,         "botMoveWallOffsetPct",          60)       \
	INT (BOT_MOVE_WALL_COST,               "botMoveWallCost",               5)        \
	INT (BOT_MOVE_WALL_COST_CAP,           "botMoveWallCostCap",            15)       \
	INT (BOT_MOVE_WALL_COST_LOW,           "botMoveWallCostLow",            3)        \
	/* every watched walk: extra cost of a turn or a diagonal step that shaves a      \
	   blocked corner tile (the taut path around a building corner) */               \
	INT (BOT_MOVE_CORNER_COST,             "botMoveCornerCost",             15)       \
	/* % of U-turn re-plans (first step reverses a step taken < 1.5 s ago) that first \
	   turn toward the new way and stop for MinMs..MaxMs */                          \
	INT (BOT_MOVE_UTURN_HESITATE_PCT,      "botMoveUturnHesitatePct",       60)       \
	INT (BOT_MOVE_UTURN_MIN_MS,            "botMoveUturnMinMs",             300)      \
	INT (BOT_MOVE_UTURN_MAX_MS,            "botMoveUturnMaxMs",             900)      \
	/* facing: the NPC the bot greets, the player it answers, a player passing an     \
	   idle bot (instead of a random direction) */                                    \
	INT (BOT_MOVE_FACE_NPC_PCT,            "botMoveFaceNpcPct",             85)       \
	INT (BOT_MOVE_FACE_SPEAKER_PCT,        "botMoveFaceSpeakerPct",         75)       \
	INT (BOT_MOVE_FACE_PLAYER_PCT,         "botMoveFacePlayerPct",          40)       \
	/* place pauses: a short stop after opening a door, and before stepping onto      \
	   stairs; and the share of the random mid-street observed pauses that is moved   \
	   to the next door or stairs instead (capped at PlacePauseDeferMaxMs) */         \
	INT (BOT_MOVE_DOOR_PAUSE_PCT,          "botMoveDoorPausePct",           50)       \
	INT (BOT_MOVE_STAIR_PAUSE_PCT,         "botMoveStairPausePct",          40)       \
	INT (BOT_MOVE_PLACE_PAUSE_MIN_MS,      "botMovePlacePauseMinMs",        200)      \
	INT (BOT_MOVE_PLACE_PAUSE_MAX_MS,      "botMovePlacePauseMaxMs",        700)      \
	INT (BOT_MOVE_PAUSE_TO_PLACE_PCT,      "botMovePauseToPlacePct",        50)       \
	INT (BOT_MOVE_PLACE_PAUSE_DEFER_MAX_MS, "botMovePlacePauseDeferMaxMs",  6000)     \
	/* log a [MOVE_WALK] line per new walk of every watched bot (default: cast-watched \
	   bots only) */                                                                  \
	BOOL(BOT_MOVE_LOG_ALL,                 "botMoveLogAll",                 false)    \
	/* --- #71/#72 trading (bot_trade.cpp), appended so no ordinal moves ---          \
	   #71: the partner of an open bot trade can say "2 great health potion", "all",  \
	   "yes" and the bot re-offers exactly that. Runtime: /cavebot trade chat. */     \
	BOOL(BOT_TRADE_CHAT,                   "botTradeChat",                  true)     \
	/* #72/#450: a "wtb X" / "wts X" in the Advertising channel (only) gets ONE PM    \
	   quote from a sleeping bot; "yes" sends that bot to the player. Runtime:        \
	   /cavebot trade router. */                                                      \
	BOOL(BOT_TRADE_ROUTER,                 "botTradeRouter",                true)     \
	/* #72: seconds before the same player gets another answer for the same item */   \
	INT (BOT_TRADE_ROUTER_COOLDOWN_SEC,    "botTradeRouterCooldownSec",     60)       \
	/* #72/#450: seconds a quoted deal waits for the player's yes (0-900) */          \
	INT (BOT_TRADE_ROUTER_HOLD_SEC,        "botTradeRouterHoldSec",         180)      \
	/* #71: after 3 wrong payments the bot also names the scammer in the advertising  \
	   channel (false = only out loud). Runtime: /cavebot trade scamcall. */          \
	BOOL(BOT_TRADE_SCAM_CALL,              "botTradeScamCall",              true)

// ============================================================================
// #80 GUILD ASSIST (bot_guild_assist.cpp): a guild bot that takes up a fight with a non-ally player
// calls guild allies (awake ones nearby walk over; hibernated ones are woken one at a time through the
// ordinary proximity wake, so the in-view guard makes them walk in). Needs botGuildsEnable. Allies
// engage only a SKULLED attacker that passes the #123 gang limits (botGangMinVictimLevel,
// botGangMaxLevelRatio), so an ally never takes a skull and never ganks a low level. Woken allies wait
// out PZ lock and skull; #452: then every ally rerolls its next activity (party-disband path), no logout.
//
// Expanded at the very END of ConfigKey_t (after BOT_MOVEMENT_CONFIG_KEYS), so no existing ordinal
// moves. Read by the .so only. Needs a FULL rebuild. The runtime switch `/cavebot guilds assist on|off`
// starts from botGuildAssistEnable at every engine load.
// ============================================================================
#define BOT_GUILD_ASSIST_CONFIG_KEYS(INT, BOOL, STR)                                 \
	/* master default of the runtime switch; false = no organic call is ever opened  \
	   (the assisttest hook still works) */                                          \
	BOOL(BOT_GUILD_ASSIST_ENABLE,           "botGuildAssistEnable",          true )   \
	/* % of eligible attacks that open a call (the rest fight alone, as before) */   \
	INT (BOT_GUILD_ASSIST_CHANCE_PCT,       "botGuildAssistChancePct",       70)      \
	/* awake allies: same floor, within this many tiles (Chebyshev) of the victim */  \
	INT (BOT_GUILD_ASSIST_RADIUS,           "botGuildAssistRadius",          30)      \
	/* hibernated allies: same floor, virtual position within this many tiles */     \
	INT (BOT_GUILD_ASSIST_WAKE_RADIUS,      "botGuildAssistWakeRadius",      45)      \
	/* allies per call (awake + woken), and how many of them may be woken */          \
	INT (BOT_GUILD_ASSIST_MAX_ALLIES,       "botGuildAssistMaxAllies",       3)       \
	INT (BOT_GUILD_ASSIST_MAX_WAKES,        "botGuildAssistMaxWakes",        2)       \
	/* one wake attempt per call per this many ms (paced login) */                   \
	INT (BOT_GUILD_ASSIST_WAKE_SPACING_MS,  "botGuildAssistWakeSpacingMs",   4000)    \
	/* a call takes joins / wakes / approaches for this long */                       \
	INT (BOT_GUILD_ASSIST_CALL_TTL_MS,      "botGuildAssistCallTtlMs",       90000)   \
	/* no new organic call from the same guild for this long after one opened */     \
	INT (BOT_GUILD_ASSIST_GUILD_COOLDOWN_MS, "botGuildAssistGuildCooldownMs", 600000)  \
	/* server-wide cap on open calls */                                               \
	INT (BOT_GUILD_ASSIST_MAX_CALLS,        "botGuildAssistMaxCalls",        3)       \
	/* #80 round 13: up to botGuildAssistMaxWakes wakes per call may pass a full density ring */ \
	BOOL(BOT_GUILD_ASSIST_DENSITY_RESERVE,  "botGuildAssistDensityReserve",  true)    \
	/* #452: % chance that each eligible guildmate answers a call (besides the call's own chance) */ \
	INT (BOT_GUILD_ASSIST_ALLY_CHANCE_PCT,  "botGuildAssistAllyChancePct",   60)

// ============================================================================
// #81 PLAYER GUILDS OPT IN (bot_guild_player.cpp): a real guild invites a bot the stock way (a
// guild_invites row: the website, or the in-game PM verb `ginvite`, which writes that row); the bot
// accepts or declines by the rules below, writes only its own invite/membership rows (async, bot-DB
// worker), and speaks a little in the guild channel (data/bot_chat/guild_talk.json, rule based).
// In game also the player command `/botguild invite|kick <bot>` (#452). Leave/kick: the website,
// `/botguild kick`, the PM verb `gkick` (leader/vice), or `/cavebot guilds playerkick`.
// A bot in a bot guild (#78) always declines. #452: a guild at war is refused; guild assist (#80) covers
// player guilds too (a real member hit by a player calls the guild's bots).
//
// Expanded at the very END of ConfigKey_t (after BOT_GUILD_ASSIST_CONFIG_KEYS): no ordinal moves.
// Read by the .so only. Needs a FULL rebuild. The runtime switch `/cavebot guilds players on|off`
// starts from botGuildPlayersEnable at every engine load; off = no query, no write, no line.
// ============================================================================
#define BOT_GUILD_PLAYERS_CONFIG_KEYS(INT, BOOL, STR)                                \
	/* master default of the runtime switch */                                       \
	BOOL(BOT_GUILD_PLAYERS_ENABLE,          "botGuildPlayersEnable",         true )  \
	/* seconds between two reads of invites/memberships (a verb invite reads at once) */ \
	INT (BOT_GUILD_PLAYERS_POLL_SEC,        "botGuildPlayersPollSec",        60)     \
	/* bots per player guild */                                                      \
	INT (BOT_GUILD_PLAYERS_MAX_BOTS,        "botGuildPlayersMaxBots",        5)      \
	/* % of invites that pass the rules and are accepted (the rest: "declined") */   \
	INT (BOT_GUILD_PLAYERS_ACCEPT_PCT,      "botGuildPlayersAcceptPct",      85)     \
	/* bot level <= this x the guild's highest real member (0 = no level rule) */    \
	INT (BOT_GUILD_PLAYERS_MAX_LEVEL_RATIO, "botGuildPlayersMaxLevelRatio",  3)      \
	/* one accepted bot per guild per this many seconds (later invites wait) */      \
	INT (BOT_GUILD_PLAYERS_JOIN_COOLDOWN_SEC, "botGuildPlayersJoinCooldownSec", 600)

// ============================================================================
// #450 TRADING SLICE 3 (bot_trade.cpp): "the bot comes to you". A deal agreed by PM after a wtb/wts in
// the Advertising channel sends a hibernated bot: it wakes off-screen (in-view guard), walks to the
// player, makes the agreed goods (or coins) on the spot as a temporary item, opens the trade itself,
// checks the player's offer, accepts, and walks off-screen to log out.
//
// Expanded at the very END of ConfigKey_t (after BOT_GUILD_PLAYERS_CONFIG_KEYS): no ordinal moves.
// Read by the .so only. Needs a FULL rebuild.
// ============================================================================
#define BOT_TRADE_DELIVERY_CONFIG_KEYS(INT, BOOL, STR)                               \
	/* completed trades one bot makes with one player (any kind; in memory, 0 = no   \
	   limit). The router skips a bot at the limit; a window request is refused. */  \
	INT (BOT_TRADE_PAIR_LIMIT,              "botTradePairLimit",             3)

// ============================================================================
// #482 BOOT WARM START (bot_engine.cpp, bootWarmStart): at a fresh boot every bot without a saved task
// logs in where its row says -- for a new database that is mostly a temple or a depot, so the whole
// population walks out of the same few tiles at once. Within the boot window, a share of those bots
// starts mid-activity instead: mid-hunt on a random patrol node of a hunt it could have picked, or
// dwelling at a town spot (depot, shop, NPC, dock). A bot restored from bot_state_persistence is never
// touched. Off (0) by default; the local launcher and config.lua turn it on.
//
// Expanded at the very END of ConfigKey_t (after BOT_TRADE_DELIVERY_CONFIG_KEYS): no ordinal moves.
// Read by the .so only. Needs a FULL rebuild.
// ============================================================================
#define BOT_BOOT_WARM_CONFIG_KEYS(INT, BOOL, STR)                                \
	/* % of bots activated in the boot window with no saved task that start      \
	   mid-activity (0 = off: everybody starts where the DB row says) */         \
	INT (BOT_BOOT_WARM_PCT,                 "botBootWarmStartPct",           0)  \
	/* of those, % placed mid-hunt (the rest dwell at a town spot) */            \
	INT (BOT_BOOT_WARM_HUNT_PCT,            "botBootWarmStartHuntPct",       70) \
	/* seconds after the server process started during which activations count   \
	   as boot activations (a later re-activation never warm-starts) */          \
	INT (BOT_BOOT_WARM_WINDOW_SEC,          "botBootWarmStartWindowSec",     900)

// ============================================================================
// Human chat corpus in local speech (#416, ported from feat/humanlike-behaviour-model round 2):
// data/bot/authored/chat_lines.csv / chat_pairs.csv / chat_langs.csv, bot_chat.cpp. With
// botChatCorpus on, the ambient local-chat slot (bot_liveness.cpp) draws its lines from the corpus
// instead of phrases.json idle/banter, under the same observer gate, cooldown and per-player
// throttle; replies (keyword and corpus) work on top. Bots never post the corpus on World Chat.
//
// The behaviour-model branch declares these same keys in its BOT_HUMANLIKE_CONFIG_KEYS; once that
// table is in this file it owns them and this table is empty, so a merge cannot define them twice.
// Expanded at the very END of ConfigKey_t (after BOT_BOOT_WARM_CONFIG_KEYS): no ordinal moves.
// Read by the .so only. Needs a FULL rebuild.
// ============================================================================
#ifdef BOT_HUMANLIKE_CONFIG_KEYS
	#define BOT_CHAT_CORPUS_CONFIG_KEYS(INT, BOOL, STR)
#else
	#define BOT_CHAT_CORPUS_CONFIG_KEYS(INT, BOOL, STR)                                  \
		/* languages a bot may speak in local chat, comma-separated ISO codes or        \
		   aliases (eng swe port pol sp ger dut nor dan fin; "all" = every corpus       \
		   language). Each bot has a stable language from the corpus' speaker shares;   \
		   a bot whose language is not listed speaks the English translation */         \
		STR (BOT_CHAT_LANGUAGES,               "botChatLanguages",              "en")   \
		/* master switch: the ambient local-chat slot says corpus lines (false = the    \
		   phrases.json idle / banter lines, as before) */                              \
		BOOL(BOT_CHAT_CORPUS,                  "botChatCorpus",                 true)   \
		/* a corpus line is followed by another from the same bot with this chance,     \
		   after a gap drawn lognormal through the p50 / p90 below */                   \
		INT (BOT_CHAT_BURST_PCT,               "botChatBurstPct",               50)     \
		INT (BOT_CHAT_BURST_GAP_P50_MS,        "botChatBurstGapP50Ms",          3500)   \
		INT (BOT_CHAT_BURST_GAP_P90_MS,        "botChatBurstGapP90Ms",          14000)  \
		/* conversations: a corpus line said near another awake bot gets a reply with   \
		   this chance (x DecayPct per exchange, at most MaxDepth replies), from the    \
		   mined reply pairs, after a typing delay (p50 / p90, + 30 ms per character).  \
		   PlayerPct: the same for a real player's line no keyword reply took */        \
		INT (BOT_CHAT_REPLY_PCT,               "botChatReplyPct",               45)     \
		INT (BOT_CHAT_REPLY_DECAY_PCT,         "botChatReplyDecayPct",          65)     \
		INT (BOT_CHAT_REPLY_MAX_DEPTH,         "botChatReplyMaxDepth",          4)      \
		INT (BOT_CHAT_REPLY_DELAY_P50_MS,      "botChatReplyDelayP50Ms",        1800)   \
		INT (BOT_CHAT_REPLY_DELAY_P90_MS,      "botChatReplyDelayP90Ms",        5000)   \
		INT (BOT_CHAT_REPLY_PLAYER_PCT,        "botChatReplyPlayerPct",         10)     \
		/* log every corpus line as [CHAT_CORPUS] (default: cast-watched bots only) */  \
		BOOL(BOT_CHAT_CORPUS_LOG_ALL,          "botChatCorpusLogAll",           false)
#endif

// ============================================================================
// Seasonal event strategies (bot_event.cpp): while one of the core's own
// seasonal events runs (A Piece of Cake, Halloween's Mutated Pumpkin), a bot's next-task roll may
// send it there. The event's own state is read from the core (KV keys, storages, spawned
// creatures); these keys only shape how many bots go and for how long.
// Expanded at the very END of ConfigKey_t (after BOT_CHAT_CORPUS_CONFIG_KEYS): no ordinal moves.
// Read by the engine only. Needs a FULL rebuild.
// ============================================================================
#define BOT_EVENT_CONFIG_KEYS(INT, BOOL, STR)                                        \
	/* master switch (runtime: /cavebot event on|off) */                             \
	BOOL(BOT_EVENT_ENABLE,                 "botEventEnable",                true)     \
	/* per next-task roll, while an event runs and the bot is eligible: the chance    \
	/* A bot blocked on the way to an event spot by somebody it may not walk    \
	   through rolls this once per blocker: hit = push him a tile aside through the   \
	   stock drag, miss (or no push possible) = the wait beside the way.         \
	   0 = never push, 100 = always try */                                           \
	INT (BOT_CROWD_PUSH_CHANCE_PCT,        "botCrowdPushChancePct",         70)       \
	/* The same push for an NPC that blocks the way (same roll, path, tile and  \
	   cooldown). Off by default: on Global no player can push an NPC, and the stock  \
	   drag refuses every NPC anyway (Npc::isPushable / canInteract); on only acts on \
	   a core that lets players push NPCs. Never while somebody talks to the NPC */   \
	BOOL(BOT_CROWD_PUSH_NPCS,              "botCrowdPushNpcs",              false)    \
	   that it goes to the event instead of the normal activity table */              \
	INT (BOT_EVENT_JOIN_CHANCE_PCT,        "botEventJoinChancePct",         25)       \
	/* most bots on ONE event at once (min'd with the event's own cap) */             \
	INT (BOT_EVENT_MAX_BOTS,               "botEventMaxBots",               60)       \
	/* how long a bot stays at the event once it arrived */                           \
	INT (BOT_EVENT_PERFORM_MIN_SEC,        "botEventPerformMinSec",         600)      \
	INT (BOT_EVENT_PERFORM_MAX_SEC,        "botEventPerformMaxSec",         1500)     \
	/* below this HP percent a bot leaves the fight (retreat) */                      \
	INT (BOT_EVENT_RETREAT_HP_PCT,         "botEventRetreatHpPct",          35)       \
	/* A bot blocked on the way to an event spot by somebody it may not walk    \
	   through rolls this once per blocker: hit = push him a tile aside through the   \
	   stock drag, miss (or no push possible) = the wait beside the way.         \
	   0 = never push, 100 = always try */                                           \
	INT (BOT_CROWD_PUSH_CHANCE_PCT,        "botCrowdPushChancePct",         70)       \
	/* The same push for an NPC that blocks the way (same roll, path, tile and  \
	   cooldown). Off by default: on Global no player can push an NPC, and the stock  \
	   drag refuses every NPC anyway (Npc::isPushable / canInteract); on only acts on \
	   a core that lets players push NPCs. Never while somebody talks to the NPC */   \
	BOOL(BOT_CROWD_PUSH_NPCS,              "botCrowdPushNpcs",              false)    \
	/* Simulated bot votes: no bot is woken, every minute of real time each open poll    \
	   rolls its chance (percent, decimals allowed, 0 = off) and a hit adds one vote     \
	   to the real tally. The other keys hold the shares of the choices,                 \
	   "name=number,..." (no number above 0 = equal shares).                             \
	   Read by data/scripts/bot_events/vote_sim.lua */                                   \
	BOOL(BOT_VOTES_ENABLE,                 "botVotesEnable",                true)        \
	STR (BOT_VOTES_ORAMOND_CHANCE,         "botVotesOramondChance",         "1.5")       \
	STR (BOT_VOTES_ORAMOND_TOPICS,         "botVotesOramondTopics",         "shortcut=40,dungeon=30,boss=20,raid=10") \
	STR (BOT_VOTES_ORAMOND_SHORTCUT,       "botVotesOramondShortcut",       "minotaurs=1,fungi=1,catacombs=1") \
	STR (BOT_VOTES_ORAMOND_DUNGEON,        "botVotesOramondDungeon",        "golems=1,minotaurs=1,wrath=1") \
	STR (BOT_VOTES_ORAMOND_BOSS,           "botVotesOramondBoss",           "bullwark=1,lisa=1,gloothfairy=1") \
	STR (BOT_VOTES_ORAMOND_RAID,           "botVotesOramondRaid",           "minotaurs=1,mechanical=1,wildlife=1") \
	STR (BOT_VOTES_COLOURS_CHANCE,         "botVotesColoursChance",         "1")         \
	STR (BOT_VOTES_COLOURS_WIZARDS,        "botVotesColoursWizards",        "orange=1,green=1,violet=1") \
	STR (BOT_VOTES_BEWITCHED_CHANCE,       "botVotesBewitchedChance",       "50")        \
	STR (BOT_VOTES_LULLABY_CHANCE,         "botVotesLullabyChance",         "5")         \
	STR (BOT_VOTES_VINTAGE_CHANCE,         "botVotesVintageChance",         "0.4")       \
	STR (BOT_VOTES_ANNIVERSARY_CHANCE,     "botVotesAnniversaryChance",     "10")

// ============================================================================
// WORLD_AREA tunables (#5 area music, #71 ambient bots stay in cities).
//
// Both read the Cyclopedia area index (src/game/zones/world_areas.hpp), filled from the Discovery
// System geometry by data/scripts/lib/world_areas.lua. Area music is Lua
// (data/scripts/globalevents/area_music.lua); the city rule is the bot engine's.
// Expanded at the very END of ConfigKey_t (after BOT_EVENT_CONFIG_KEYS): no ordinal moves.
// Needs a FULL rebuild.
// ============================================================================
#define WORLD_AREA_CONFIG_KEYS(INT, BOOL, STR)                                       \
	/* #5: play the official area track (0x85 music) to real players and cast         \
	   viewers a few seconds after they arrive in a Cyclopedia area */                  \
	BOOL(AREA_MUSIC_ENABLE,                "areaMusicEnable",               true)     \
	/* #5: a track does not come back for this long (random in [min,max]) */          \
	INT (AREA_MUSIC_COOLDOWN_MIN_SEC,      "areaMusicCooldownMinSec",       600)      \
	INT (AREA_MUSIC_COOLDOWN_MAX_SEC,      "areaMusicCooldownMaxSec",       1200)     \
	/* #5: city ambience (data-global/scripts/custom/ambient_sounds.lua) */           \
	BOOL(AREA_AMBIENCE_ENABLE,             "areaAmbienceEnable",            true)     \
	/* #71: ambient bots (idle, dwelling, roaming) appear only inside a city area:    \
	   roam anchors, staging, legs and idle wakes (PLACE_GUARD reason "city").        \
	   Hunters, travellers, quests, events and parties are not affected. */           \
	BOOL(BOT_AMBIENT_CITIES_ONLY,          "botAmbientCitiesOnly",          true)

// ============================================================================
// Bot population (pool size + level range, time-of-day online count).
//
// data/scripts/lib/bot_pool.lua reconciles the bot characters in the DB with botPoolSize /
// botMinLevel / botMaxLevel at startup (BotStartup), before any bot loads. The defaults describe
// the shipped 997-bot pool (tools/bot_population_generator/generate.py LEVEL_TIERS), and an
// unchanged config writes nothing. Read by Lua only.
// doPopulationManagement (bot_engine.cpp) scales the active bots by a 24-hour curve. Off by
// default: off = every loaded bot active, exactly as before. Read by the engine only.
// Expanded at the very END of ConfigKey_t (after WORLD_AREA_CONFIG_KEYS): no ordinal moves.
// Needs a FULL rebuild.
// ============================================================================
#define BOT_POPULATION_CONFIG_KEYS(INT, BOOL, STR)                                   \
	/* Bot characters in the DB (the pool botPlayersOnline draws from); a       \
	   smaller value retires bots (kept, never loaded), a bigger one restores         \
	   retired bots first, then creates new ones */                                   \
	INT (BOT_POOL_SIZE,                    "botPoolSize",                   997)      \
	/* Level range of the pool; the level shape of LEVEL_TIERS is scaled into   \
	   it (min clamped to >= 8, max to <= 5000) */                                    \
	INT (BOT_MIN_LEVEL,                    "botMinLevel",                   8)        \
	INT (BOT_MAX_LEVEL,                    "botMaxLevel",                   1800)     \
	/* Master switch for the hourly online curve (off = every loaded bot on) */ \
	BOOL(BOT_POPULATION_TIME_OF_DAY,       "botPopulationTimeOfDay",        false)    \
	/* 24 percentages of the loaded bots, hour 0..23 (server local time); an    \
	   hour holds its value and its last 30 minutes ramp into the next one */         \
	STR (BOT_POPULATION_HOURLY_PCT,        "botPopulationHourlyPct",                  \
		"60,45,32,22,17,15,17,22,30,38,46,54,60,64,68,72,78,85,93,100,100,92,82,72")   \
	/* Hard floor of online bots (capped at the loaded count; 0 = none) */      \
	INT (BOT_POPULATION_MIN_ONLINE,        "botPopulationMinOnline",        0)        \
	/* Most bots logged in or out per minute after the boot window */           \
	INT (BOT_POPULATION_STEP_PER_MIN,      "botPopulationStepPerMin",       60)       \
	/* A curve logout with a free bed of a bot-owned house within 30 tiles     \
	   ends asleep in that bed with this chance (0..100; 0 = never) */               \
	INT (BOT_POPULATION_BED_LOGOUT_PCT,    "botPopulationBedLogoutPct",     70)       \
	/* Lure (BOT_LURE_KITE_CONFIG_KEYS), here only because keys are append-only: pack  \
	   size for a solo hunt whose script leaves min_monsters at 0, or whose own number \
	   wants a higher level. 0 or 1 = off */                                          \
	INT (BOT_LURE_DEFAULT_MIN,             "botLureDefaultMin",             2)        \
	/* botLureMaxMs for a pack of two: how long a lone monster is towed along */      \
	INT (BOT_LURE_PAIR_MAX_MS,             "botLurePairMaxMs",              20000)    \
	/* Residents of each starter island, in percent of the loaded bots (1-20 of  \
	   them, on top of botPlayersOnline); 0 = none */                                 \
	INT (BOT_ROOKSTAYERS_PCT,              "botRookstayersPct",             2)

// ============================================================================
// Every BOT_* table above, for code that must visit ALL bot keys regardless of where each table
// is expanded in ConfigKey_t (the order here is NOT the enum order and must not be used as one).
//
// Used by the Lua `configKeys` registration (config_functions.cpp, #154): magic_enum only sees
// ordinals up to MAGIC_ENUM_RANGE_MAX (500, src/pch.hpp), and upstream inserts new core keys
// mid-enum on every sync, which pushes BOT_* keys past that line and silently drops them from
// Lua. A new BOT_* table must be added here too, or Lua cannot read its keys.
// ============================================================================
// botRandomPkMinVictimLevel: random PK (bot_combat.cpp checkRandomPK) never picks a character below
// this level (0 = no floor). feat/humanlike-behaviour-model declares the same key in its
// BOT_HUMANLIKE_CONFIG_KEYS; once that table is in this file it owns the key and this is empty, so a
// merge cannot define it twice. Delete this block then.
#ifdef BOT_HUMANLIKE_CONFIG_KEYS
	#define BOT_RANDOM_PK_LEVEL_KEY(INT)
#else
	#define BOT_RANDOM_PK_LEVEL_KEY(INT) INT (BOT_RANDOM_PK_MIN_VICTIM_LEVEL, "botRandomPkMinVictimLevel", 50)
#endif

// ============================================================================
// Boss raids (bot_boss.cpp): once a day about 38 bots do warzones 1, 2 and 3 as one group, and later warzones 4, 5 and 6.
// Expanded at the very END of ConfigKey_t: no ordinal moves. Read by the engine only. FULL rebuild.
// ============================================================================
#define BOT_RAID_CONFIG_KEYS(INT, BOOL, STR)                                         \
	/* master switch (runtime: /cavebot raid on|off) */                              \
	BOOL(BOT_RAID_ENABLE,                  "botRaidEnable",                 true)     \
	/* local time of the daily warzones; server down then = 10-20 min after its start */ \
	STR (BOT_WARZONE_TIME,                 "botWarzoneTime",                "19:30")  \
	/* no raid with fewer bots; that many are called */                              \
	INT (BOT_WARZONE_MIN_BOTS,             "botWarzoneMinBots",             30)       \
	INT (BOT_WARZONE_MAX_BOTS,             "botWarzoneMaxBots",             38)       \
	INT (BOT_WARZONE_MIN_LEVEL,            "botWarzoneMinLevel",            100)      \
	/* the knight that holds the bosses */                                           \
	INT (BOT_WARZONE_TANK_MIN_LEVEL,       "botWarzoneTankMinLevel",        350)      \
	/* the second raid of the day: warzones 4, 5 and 6; the numbers of bots are the same */ \
	STR (BOT_DEEP_WARZONE_TIME,            "botDeepWarzoneTime",            "21:30")  \
	INT (BOT_DEEP_WARZONE_MIN_LEVEL,       "botDeepWarzoneMinLevel",        250)      \
	INT (BOT_DEEP_WARZONE_TANK_MIN_LEVEL,  "botDeepWarzoneTankMinLevel",    450)      \
	/* Percent of their turns (attack spells, runes, support spells) the bots use, 10-100 */ \
	INT (BOT_WARZONE_EFFICIENCY_PCT,       "botWarzoneEfficiencyPct",       100)      \
	INT (BOT_DEEP_WARZONE_EFFICIENCY_PCT,  "botDeepWarzoneEfficiencyPct",   100)      \
	/* The same for the seasonal events, "name=percent, ..."; an event that is missing has 100 */ \
	STR (BOT_EVENT_EFFICIENCY_PCT,         "botEventEfficiencyPct",         "")

// ============================================================================
// Bot efficiency (bot_efficiency.cpp): percent of their turns bots use to attack, heal, drink, shield and taunt, 50-100.
// Events and raids have the keys above. Expanded at the very END of ConfigKey_t: no ordinal moves. FULL rebuild.
// ============================================================================
#define BOT_EFFICIENCY_CONFIG_KEYS(INT, BOOL, STR)                                                       \
	INT (BOT_HUNT_EFFICIENCY_PCT,                   "botHuntEfficiencyPct",               100)            \
	INT (BOT_TEAM_HUNT_EFFICIENCY_PCT,              "botTeamHuntEfficiencyPct",           100)            \
	INT (BOT_TEAM_HUNT_WITH_PLAYER_EFFICIENCY_PCT,  "botTeamHuntWithPlayerEfficiencyPct", 100)            \
	INT (BOT_PVP_EFFICIENCY_PCT,                    "botPvpEfficiencyPct",                100)

#define BOT_ALL_CONFIG_KEY_TABLES(INT, BOOL, STR)    \
	BOT_NAV_REALISM_CONFIG_KEYS(INT, BOOL, STR)         \
	BOT_ACTIVITY_CONFIG_KEYS(INT, BOOL, STR)            \
	BOT_MARKET_CONFIG_KEYS(INT, BOOL, STR)              \
	BOT_PARTY_TRAIL_CONFIG_KEYS(INT, BOOL, STR)         \
	BOT_AMBIENT_ROAM_CONFIG_KEYS(INT, BOOL, STR)        \
	BOT_CORPSE_LOOT_CONFIG_KEYS(INT, BOOL, STR)         \
	BOT_ACTIVITY_PCT_CONFIG_KEYS(INT, BOOL, STR)        \
	BOT_LURE_KITE_CONFIG_KEYS(INT, BOOL, STR)           \
	BOT_SHRINE_CONFIG_KEYS(INT, BOOL, STR)              \
	BOT_AUDIT_CONFIG_KEYS(INT, BOOL, STR)               \
	BOT_PVP_SANITY_CONFIG_KEYS(INT, BOOL, STR)          \
	BOT_CAMERA_CONFIG_KEYS(INT, BOOL, STR)              \
	BOT_SPAR_CONFIG_KEYS(INT, BOOL, STR)                \
	BOT_REALISM_CONFIG_KEYS(INT, BOOL, STR)             \
	BOT_LEARNING_CONFIG_KEYS(INT, BOOL, STR)            \
	BOT_MOVEMENT_CONFIG_KEYS(INT, BOOL, STR)            \
	BOT_GUILD_ASSIST_CONFIG_KEYS(INT, BOOL, STR)                                     \
	BOT_GUILD_PLAYERS_CONFIG_KEYS(INT, BOOL, STR)                                    \
	BOT_TRADE_DELIVERY_CONFIG_KEYS(INT, BOOL, STR)                               \
	BOT_BOOT_WARM_CONFIG_KEYS(INT, BOOL, STR)                                \
	BOT_CHAT_CORPUS_CONFIG_KEYS(INT, BOOL, STR)          \
	BOT_EVENT_CONFIG_KEYS(INT, BOOL, STR)                \
	WORLD_AREA_CONFIG_KEYS(INT, BOOL, STR)               \
	BOT_POPULATION_CONFIG_KEYS(INT, BOOL, STR)           \
	BOT_RAID_CONFIG_KEYS(INT, BOOL, STR)                 \
	BOT_EFFICIENCY_CONFIG_KEYS(INT, BOOL, STR)
