# Bot Player System — Reference

Autonomous "bot players" that populate the world: they hunt, travel between
cities, chat, trade on the market, own houses, form parties, and defend
themselves — so a low-population server feels alive. A companion **Cast** system
lets anyone spectate a live character (including bots) without an account.

This is a concise operator/user reference. For day-to-day setup see the repo
`README.md`; this file covers behavior, commands, and configuration in full.

---

## 1. Architecture (why it's built this way)

- **C++ engine in a hot-reloadable shared library.** The bot AI lives in
  `libbot_engine.so` (built from `src/creatures/players/bot/bot_engine.cpp`) and
  is loaded via `dlopen` at runtime, separate from the main `canary` binary.
  - **Why C++, not Lua:** the engine ticks up to hundreds of bots every 100 ms
    (pathfinding, spectator scans, combat decisions, chat). The original Lua
    prototype became a CPU/GC bottleneck at that scale; native C++ removed the
    lag spikes. A thin Lua layer (`data/scripts/lib/bot_system.lua` and friends)
    still handles orchestration and data loading.
  - **Why a separate `.so`:** it rebuilds in ~30 s and can be swapped live, so
    iteration doesn't require a full server rebuild or kicking players.
- **`/cavebot reload`** (god command) hot-swaps the engine with no restart:
  deactivate bots → unload old `.so` → load new `.so` → reload hunt + chat data →
  re-register bot players → re-activate the ones that were active. It also
  re-reads the chat corpus and the `bot*` tuning keys.
- Bots are real `Player` rows (account id `65000`), loaded by the server at
  startup — not fake creatures. They appear on the map, in battle lists, on the
  website online list, and can be spectated.

---

## 2. Population & how many are online

- The database seeds ~**997** bot characters across the game's cities, spread by
  level and vocation. You do **not** run all of them.
- **`botPlayersOnline`** (config.lua, default **500**) sets how many load at
  startup, drawn evenly across the level/vocation/town spread. Range **0 → the pool
  size** (`botPoolSize`). Set `0` to disable bots entirely.
- **The pool itself follows config.lua:** `botPoolSize` (default **997**),
  `botMinLevel` (**8**, at least 8) and `botMaxLevel` (**1300**, at most 5000; the shipped database
  is seeded with 1800). Change them and restart; `BotStartup` reconciles the DB before any bot loads
  (`data/scripts/lib/bot_pool.lua`, journal `[BOT_POOL]`):
  - **Unchanged config writes nothing.** The applied value sits in `bot_startup_config`
    (`pool_config` = `size:min:max`); a match logs `[BOT_POOL] unchanged`. The first boot
    without a stored value adopts the pool as it is when the config is the seeded 997:8:1800 (only
    the value is stored); any other config, `config.lua.dist`'s 1300 included, is applied once.
  - **Levels:** the shape of the shipped pool (`generate.py` `LEVEL_TIERS`, 997 slots, levels
    8-1800; the DB matches it exactly) is scaled to `botPoolSize` slots and into
    [`botMinLevel`, `botMaxLevel`]. Bots are ranked by (level, id) and take the slot at their
    quantile, so growing or shrinking keeps each bot within a few levels; a range change moves
    them. A re-levelled bot gets level, experience, vocation (promoted at 20, base kept),
    health, mana and cap from the generator's formulas; skills stay 100; its gear follows at the
    next login (`equipBot` equips from the level on every activation).
  - **Smaller pool = retired, not deleted.** A stratified pick by level is kept; the rest are
    listed in `bot_pool_retired` and never loaded. Their rows stay untouched (items, depot,
    house, guild membership, market offers, KV) -- the state every bot not picked by
    `botPlayersOnline` was always in. Deleting would be irreversible and cascade through houses,
    tile_store, market, guild and KV rows.
  - **Bigger pool:** retired bots come back first (stratified by level, with their old houses
    and items), then new bots are created: the players row of an existing bot of the chosen
    base vocation, copied with a new id (above the bot range, skipping used ids), a new name (a
    first name and a surname of two existing bots, never an existing player name, at most 20
    characters), the slot's level and the formulas, the home temple as position and a clean
    state; outfits and mounts copied from the same bot. Base vocation and town are picked so the
    counts stay even.
  - Log line: `[BOT_POOL] reconciled size= min= max= (was ...): pool A -> B | retired= restored=
    created= relevelled= failed=`. A failed step leaves the config unmarked, so the next boot
    reconciles again (every step is idempotent).
  - **Premium:** the bots' account must be premium, or the server refuses most attack spells of every vocation with a
    grey puff. Every start checks `accounts.lastday` of the bot account and moves it to 2100 when it is earlier
    (`BotPool.ensurePremium`, journal `[BOT_POOL] the bot account's premium time ended ...`).
- **Time-of-day population (off by default):** `botPopulationTimeOfDay = true` makes the
  online bots follow `botPopulationHourlyPct`, 24 percentages of `botPlayersOnline` (hours 0-23,
  server local time; an hour holds its value and its last 30 minutes ramp into the next; the
  default curve is 15 % at 5:00 and 100 % 19:00-20:29), never below `botPopulationMinOnline`
  (capped at the loaded count). Off = every loaded bot online, as before. A logout is a true
  offline (`deactivateBot`) of a bot BETWEEN tasks: IDLE/DWELLING and not on an Adventurer's Stone
  trip (or its island), a party hunt, a house / shrine / event visit, fishing or an ambient-roam
  session; never a pinned bot, a guild-assist ally or a bot a player sees (guard);
  hibernated bots first. So a lower
  target is reached as bots finish what they are doing, like players logging off after a hunt
  (measured, 500 loaded: a jump from 65 % to the 5 am floor went 325 -> 211 in 2 min, then
  ~8 bots/min as hunts ended; the real curve moves a few % per hour). A login skips a bot whose
  last position is on someone's screen. At most `botPopulationStepPerMin` (60) bots log in or out
  per minute, except the logins of the first `botBootWarmStartWindowSec` after startup.
  Journal: `[BOT_POP] hour= pct= target= floor=
  online= loaded=` on every target change and every 5 min, plus `[BOT_POP] activated=|deactivated=`
  per pass. `/cavebot schedule status` shows the same; `/cavebot schedule hour <0-23>|off` pins a
  fake hour for tests (runtime only).
  - **What a player sees follows the curve too.** With the curve on, the ambient-roam limits
    (`botRoamTargetPerCluster`, `botRoamMaxTotal`, `botRoamReserveSlots`) and the near-player wake
    density caps (inner/mid/outer) are multiplied by the hour's fraction = hour target / loaded bots
    (rounded; a positive limit never below 1, so a town always keeps one roamer per cluster; 0 stays
    0). At 500 loaded with the default curve: 5:00 (15 %) = 1 roamer per cluster, 4 total, caps 1/2,
    12:00 (60 %) = 2 per cluster, 14 total, caps 2/6; 19:00 (100 %) = the configured 3 / 24 / 3/10.
    A lowered limit only stops NEW roamers and wakes: a roamer already out keeps its session and
    leaves through the normal `session_ttl` walk-off (off-screen first, `botRoamSessionMaxMs`), so
    nobody is pulled off a player's screen and the drop is gradual. Curve off = config values,
    unchanged. Journal `[ROAM_CURVE] hour= pct= target= frac= perCluster=/base maxTotal=/base
    reserve=/base caps=i/m/o (base ...) | online= awake= roamers= near=[i,m,o] roamNear=[i,m,o]` on
    every change and every 60 s; `/cavebot roam` shows the scaled limits. No session/goodbye lines:
    bots still leave only through the paths above.
  - **Bed logouts.** A bot the curve logs out, with a free, complete bed of a bot-owned house
    (any bot's house: every bot is SUBOWNER of all of them through `botHouseAccessEnable`) within 30
    tiles, logs out asleep in that bed with `botPopulationBedLogoutPct` % (default 70; 0 = never).
    - *Bed:* the house entry on the bot's floor within 30 tiles (Chebyshev), a pillow half with a
      free stand tile beside it, found by probing the live map around the house's indexed idle
      tiles (memo 5 min per house; `House::getBeds()`/`getTiles()` are filled only as tiles are
      materialized and were empty around most bots); every `BedItem::canUse` test (both
      halves movable -- a non-movable bed with a sleeper would be duplicated by the next boot's
      tile_store load --, complete, no sleeper, premium) plus a sleeping sprite for the bot's sex;
      not claimed by another bot. An awake bot uses a bed on its own floor (the house-visit walk is
      same-floor); a hibernated one any floor of that house. Nearest stand tile wins. Only bot-owned
      houses, never a real player's house or an unowned one, the same rule as every other house
      task (`bedLogoutHouseAllowed`).
    - *Who:* each unit of the pass's logout quota is offered with probability awake/all to a random
      awake candidate (in view or not): a hit walks to its bed; else the hibernated-first fill runs
      as before (a hit lies down unseen, a miss / no bed is the ordinary logout), then off-screen
      awake bots. An awake bot a player sees logs out ONLY through a bed. One roll per bot per curve
      hour (sticky up to 10 min, also after an aborted walk); at most 4 bed scans per pass, a unit
      needing a fifth waits for the next pass. A napper already in a bed is logged out there
      (`how=napping`, no roll). A pending walker and an awake bot already lying in a bed are never
      offered again. Held (no bed path): party / human-led or assembling party, open trade,
      guild-assist ally, keepawake, roam session.
    - *Live (awake):* the BED house visit's walk, exact-tile arrival and stock `BedItem::sleep`;
      the body lies on the bed >= 1.5 s (seen), then `tickRealismTimers` takes it off the map and
      logs the bot out. Visible on purpose: a bed logout is a normal Tibia logout, so players and
      cast viewers may watch the walk, the lie-down, the body leaving and the sleeper sprite (non-bed
      curve logouts stay off-screen). Walkers only shrink the logout quota; `tickBedLogouts` (1 s,
      independent of the pass) aborts a walk on: curve/scheduler off, surplus (target rose; newest
      walkers only), bed taken, the run downgraded or ended, 120 s, busy, held, pinned, death; a bot
      hibernated mid-walk finishes the virtual way. `bed_taken`/`run_*`/`timeout` fall back to the
      ordinary logout if the curve still needs one and nobody sees the bot.
    - *Virtual (hibernated):* only when bed and stand tile are off every screen. The bot is logged
      out first (position = the pillow tile), then the bed gets its sleeper through its own load path
      (`readAttr` ATTR_SLEEPERGUID/ATTR_SLEEPSTART, as a boot restores one from tile_store) and the
      sleeping sprite (`transformToOnUse[sex]`).
    - *Wake:* the next login places the bot on its pillow tile and `finishBedWake("activate")` runs
      the stock `wakeUp` (regeneration, sleeper cleared, sprite back, login sparkle if seen); a login
      in a bed may happen in view. The bed's sleeper is saved with the house items, so a restart
      keeps it.
    - Journal `[BOT_POP] bed-walk start|arrived|abort`, `bed-logout how=live|virtual|napping seen=`,
      `bed-logout refused`, `bed-state ... sprite=ok|BAD`, `bed-wake`, counters on the 5-min `hour=`
      line and in `/cavebot schedule status`; `/cavebot schedule beds` lists pending walks and every
      offline bot a bed names; `/cavebot <bot> bedlogout` runs it for one bot (diagnosis only).
  - **A logged-out bot is never hibernated (an earlier change found).** The Lua hysteresis used to hibernate a
    bot the curve had just logged out (its cache still held it as awake): the next login kept the
    flag, ran the bot as hibernated with its body frozen in the world, and its next logout left that
    body behind. `hibernateBot` refuses a logged-out bot (`[BOT_POP] stray-hibernate refused`),
    `activateBot` clears a stray flag (`activate-cleared-hibernated`), and `deactivateBot` removes a
    flagged bot's body that is still in the world (`ghost-body removed`). Acceptance: the last two
    stay at 0.
- **`botPlayersShowAsOnline`** — `true` (default): all bots, awake or hibernated, count toward the
  displayed online list / player count, from the first seconds of a start (the rows are written before the
  bots are loaded). `false`: none of them.
- Loading is **stratified** (evenly sampled), not "first N", so any
  `botPlayersOnline` value yields a representative level/vocation/town mix.
- **Startup pacing is adaptive** (from dandpb's PR #3). One load event is pending at
  a time: it loads bots for up to 500 ms, then yields. The yield starts at 100 ms and
  rises to at most 1 s at 4× the measured pressure (a late timer, or a single load
  over 100 ms), then halves back. 500 bots load in ~55 s after "server online", with
  no multi-second dispatcher stall. Progress: `[BOT_BATCH] completed N/total`; the
  end: `All <loaded> of <planned> bots loaded as INACTIVE (<failed> failed)`.
- **ARM64 VPS:** the release binaries are AMD64. They run under QEMU user emulation
  (`qemu-user-static` + an enabled `qemu-x86_64` binfmt handler, `platform:
  linux/amd64` for the game-server container; MariaDB can stay native). This was
  tested on a 2-vCPU Ubuntu 24.04 ARM64 VPS. It is not a native ARM64 build. Loads
  are much slower under emulation, so startup backs off toward the 1 s yield and
  takes noticeably longer. That is expected; watch the `[BOT_BATCH]` lines.

---

## 3. Personalities & autonomous behavior

Each bot has a lightweight **personality** that biases how often it idles,
lingers, pauses mid-walk, and re-rolls its next activity. (`botPersonalityReroll
OnRestart` re-rolls personalities on restart when true.)

**Activity reroll** — when a bot finishes an activity it rolls the next one from
**TABLE A**, a percentage table that must sum to 100:

| Activity | Key | Default | What it does |
|---|---|---|---|
| Dwell | `botActivityDwell` | 12 | wander / stand around the current area |
| POI | `botActivityPoi` | 30 | walk to a point of interest (below) |
| Hunt | `botActivityHunt` | 10 | start an autonomous hunt |
| Party | `botActivityParty` | 2 | form or join a party hunt |
| Travel | `botActivityTravel` | 46 | travel to another city |

`botActivityRerollCooldownSec` (30s) throttles how often a bot re-rolls, and is
the single biggest lever on the whole system — it scales every activity's
absolute rate at once. A bin whose attempt fails (no eligible hunt, party cap
reached) takes a short `botActivityFallbackDwell{Min,Max}Sec` dwell instead of
donating its share to another activity.

**Points of interest (POI)** — depots, depot fronts, temples, boats, shops, NPCs,
water (fishing), houses, the Adventurer's Stone, and reward / imbuing shrines,
picked from **TABLE B** (`botPoi*`, also summing to 100) over whatever the bot's
current town actually has. `botPoiCrowdCapCount` / `botPoiCrowdCapRadius` stop a
single POI from getting overcrowded. A house visit then rolls **TABLE C**
(`botHouse*`) for what to do inside.

Full tables, defaults and the validation behaviour: **§13**. Live shares:
`/cavebot activity`. Dwell time at a POI/NPC after arrival is randomized
(`botDwellPoi*`, `botDwellNpc*`, `botDwellPostTravelSec`); the next reroll is
scheduled within `botDwellReroll{Min,Max}Sec`.

**Navigation realism** — bots do not walk like scripted NPCs:
- **Per-bot path jitter** (`botNavJitterMask`, 0-7, 0 = off) adds a tiny per-bot cost noise to
  pathfinding, so two bots walking the same route pick *different* tile-by-tile paths. Measured:
  routes go from **100% identical to ~0.1% identical** at only ~2.6% extra path length.
- **Walking lanes** (`botLaneEnable`) give each bot a persistent left / centre / right preference,
  so a shared street becomes a spread column instead of a conga line. A bot falls back to the
  centre automatically in narrow streets, on blocked or occupied tiles, and never stands on stairs
  or a teleport.
- **Route phase desync** (`botRoutePhaseDesync`) starts each bot at a *random point* in a patrol
  loop rather than the first waypoint, so bots sharing a hunt don't move as a lockstep cohort.
- **Multi-hop city routing** (`botNavGraphTowns`) chains authored routes (`A→X→B`) when no direct
  `A→B` route exists, so bots walk to places that previously required a teleport.
- **NPC approach tiles** — for every NPC the engine precomputes where a bot may legally stand to
  interact (walkable, in talk range, with line of sight). This is what lets bots trade with
  shopkeepers standing *behind counters*, from the same tile a real player would use.

**Random "alive" motions** (so bots don't look robotic):
- **Mid-walk dwell** (`botJitterDwellPct`) — stop, look around, then carry on.
- **U-turns** (`botJitterUturnPct`) — occasionally double back a few waypoints, as if the bot forgot
  something (once per bot per 10 min).
- **Changing their mind** (`botJitterRerollPct`) — abandon a city route part-way and pick a new
  destination.
- **Mid-walk pauses** — `botWalkPause*` (a small chance per route to stop briefly).
  When a real player / cast viewer is watching, longer, more human pauses kick in
  (`botWalkPauseObserved*`, up to ~20 s).
- **Turn in place** — `botTurnInPlace*`.
- **Fidget item drops** — see §9.
- **Mounts** — `botMountChancePct` chance a bot is mounted.
- **PZ roam** — `botPzRoam*` lets idle bots wander protection zones.

**Travel** is boat-based: bots walk to the boat NPC, sail to another city, and
resume activities there (no teleport in normal play).

**Feyrist** (#282) has no harbour: it is an elemental-shrine crossing, live and virtual alike.
A bot walks its town's `*~shrine:` route to the `<Town> Shrine` stand (travel_positions.csv;
13 portal towns, the ones in `shrine_entrance.lua`), steps on the town's **earth** portal, uses a
small emerald (3032) on the earth shrine and lands at (33539,32209,7); the way back uses Feyrist's
exit shrine and the hub flame with `shrine_return:<town>`, landing at that town's
`exitDestination`, then walks `shrine~depot|temple:`. Phases `walk_to_shrine` → `cross_shrine` →
`walk_from_boat`; the crossing list is built in `buildShrineCrossing` (bot_travel.cpp). A town with
no portal (Issavi, Krailos, Roshamuul, Farmine) boats to the nearest portal town first, and Feyrist
→ such a town crosses to the portal town nearest it, then boats (`[SHRINE_VIA]`). Bots below level
60 (no Threatened Dreams storage, so `gems.lua` refuses the gem) never roll Feyrist, and
`startTravel` refuses any other journey there for them (hunt, party, rendezvous, restore, admin
`travel`): `[FEYRIST_LEVEL_GATE] ... -> refused`, expected 0 outside admin commands (#336: bots
bypass quest/access requirements, not level ones). One
`[SHRINE_CROSS] bot= from= to= dir=in|out result=crossed|fallback side=live|virtual` line per
crossing; `fallback` = the scripts did not carry the bot and the engine set it on the landing.
#296 follow-ups:
- A wake drops the route, so the crossing is re-loaded at the first crossing waypoint the bot
  stands by (`[SHRINE_CROSS] ... resume wp i/n`). A journey restored after a restart at the earth
  hub continues the crossing too (`[TRAVEL_RESTORE] ... action=cross_at_hub src=storage|nearest|feyrist`):
  in, it uses the gem; out, it steps on the flame. It used to start again from Venore, the hub's
  nearest town.
- A USE_WITH is done from beside its target. The server takes the top creature of the target
  tile as the use target, so a body standing on the shrine tile makes the gem miss. The virtual
  twin now rests a bot on the waypoint before a USE_WITH, not on the target, and a route that
  runs out ends on its last waypoint. A bot body on the shrine tile is moved off
  (`use_tile_cleared mover=`). Any other body is waited for (`use_blocked by= -> waiting`, once
  per crossing), within the crossing's 90 s.
- The level gate also covers the party ways in that are not journeys. An invite from a leader
  in Feyrist is declined (`[PINVITE] declined reason=feyrist_level`), and `/party` from Feyrist
  raises the recruits' minimum level to 60. Both log `[FEYRIST_LEVEL_GATE] site=party_invite|party_command`.
- A party rendezvous move carries the bot's town with it, as an arrival does:
  `[PARTY_TOWN] bot= site=elect|staging|formation|summon|force_clear|<fallback reason> ... town= -> town=`.
  The sites are the elected leader, a member staged or teleported to its anchor, the formation
  or summon placement, and a force-cleared holder.

**Roshamuul** (#291) is served from Thais only (Captain Bluebear; Captain Chelop sails to Thais
only), so a journey between Roshamuul and any other town is two legs via Thais (`[ROSH_VIA]`;
Roshamuul ↔ Feyrist too, through Thais' shrine portal). The Thais ↔ Roshamuul leg has two modes,
picked from where the journey is going (`pickRoshamuulMode`, bot_travel.cpp), live and virtual:
- **mode 1** — the temple, depot, shops or a hunt whose name contains "Prison": walk to the Thais
  boat, say only "hi" to Bluebear, and after the usual pause teleport to the Roshamuul temple (a
  deliberate cheat), then `temple~*`. Out: `*~carpet:` to the `Roshamuul Carpet Exit` stand, then
  a one-step crossing onto the temple's flying carpet (`roshamuul_carpet.lua`, aid 4256), which
  drops the bot on the Thais temple (phases `walk_to_shrine` → `cross_shrine` → `walk_from_boat`).
- **mode 2** — anywhere else (e.g. a non-prison hunt): hi / roshamuul / yes, sail to Chelop's
  dock (33494,32567,7), walk `boat~*` (~410-500 tiles up to the town). Out: `*~boat` to Chelop,
  hi / thais / yes, sail to the Thais dock.
A bot leaves the way it came in (remembered per bot); without that memory, by the nearer exit.
One `[ROSH_TRAVEL] bot= dir=in|out mode=1|2 via=teleport|boat|carpet result=landed|crossed|fallback|timeout|pz_abort|replaced side=live|virtual secs= why=`
line per trip; `[TOWN_POS] ... rosh=` counts town/position mismatches with Roshamuul at either end.
Bounac has no travel row (its old one pointed at Captain Waverider in Liberty Bay); Bounac,
Gnomprona and Marapur have no routes, so no bot travels there.

**Which town a bot is in** (#389). `bot.townId` (the town whose routes, docks, depot and POIs the bot
uses; never the DB home, which is kept for death respawn) is re-read from the position on every step
of an awake bot and at every `syncTownIdToPos` (teleport jump, journey start/restore, resupply, wake,
the virtual LEAVING end). It used to be the temple nearest in a straight line, across water and walls:
Arator on hunt 1261's patrol (32944,32483,9) was put in Darashia, 269 tiles away across the sea and
unreachable on foot, so his next journey walked Darashia's boat routes from the Forbidden Lands (#383).
The pick is now (`pickBotTown` / `townPickCore`, bot_tick.cpp):
- **(a) hunt** — out on a hunt (HUNTING/COMBAT/FLEEING in TRAVEL_TO or PATROLLING) the bot is in its
  hunt's town (`bot.huntTownId`), unless the reach table proves that temple unreachable. Its
  travel_from is its way back, and the hibernated twin never re-reads the town on patrol anyway.
  LEAVING is excluded: a travel_from may end in another town, and the RESUPPLYING sync must read where
  the bot is.
- **(b) reach** — otherwise the temples nearest first. The **town-reach table** (`buildZTownReach`,
  bot_zgraph.cpp, rebuilt with the #138 oracle) floods each town's temple and its anchor (below)
  backwards over the portal graph with the portals' direction kept (a portal joins the components beside
  its tile to its landing's own component); O(1) per tile. It also carries the scripted step teleports
  the graph cannot see (`botnav::kZScriptedSteps`, bot_zcore.hpp: a Lua MoveEvent on an action id has no
  floor-change flag and no destination in the map). Krailos is the one known case: temple and depot on
  z8, streets on z7, and the way down is the aid-19049 step at (33657,31657,7) -> (33657,31658,8)
  (`krailos/movements_access_depot.lua`). Add a row when `/cavebot townpick x,y,z` on a town's own
  street picks another town. A straight-line town the table allows within 120 tiles (`TOWN_PICK_NEAR`)
  stays with no planner call (the common case). Otherwise the temples the table allows, the straight
  one included, nearest first, at most 3 (`TOWN_PICK_TRIES`), are asked of the z-route planner and the
  **lowest routed hop-chain estimate wins** (round 5: the straight town competes like the others).
  Planning targets the town's **anchor** (`townPickAnchor`: its `temple` POI in city_pois.csv, the street
  outside a temple that is a floor off, e.g. Ankrahmun (33197,32851,7) for the z8 temple), not the
  towns.xml temple.
- **(c) straight, fail safe** (round 4) — another town only ever wins when the planner **positively
  routes** to it (or it is the hunt's town, rule a): a table 0 bit alone never moves a bot. Nothing
  routed = the straight-line town (`failSafe` / `noalt` in the summary). A verdict not known yet keeps
  the bot's current town **only if** it is serviceable, allowed by the table from where the bot stands,
  its temple is within 400 tiles, **and** (round 6) it is the bot's hunt town or the planner has
  confirmed a route to it from this floor component (`townPickKeepable`: `kept`); otherwise the
  straight / fail-safe pick, as before #389 (`keepRefused`), and the current town is queued for
  confirmation. The table alone is not enough: it has no leg-length limit, so it links Krailos' z7
  streets to Issavi through a 164-tile same-floor leg the planner (80-tile legs) cannot make (round 6:
  a restored bot kept saved town 22 at 399 tiles and was rescued to Issavi). This covers the boot,
  restore and wake syncs: at boot nothing is confirmed, so a saved town other than the straight one is
  never kept. Straight-line distance breaks ties.
- **Planner verdicts** (round 5). A bot never plans in its own tick. A missing (component, town)
  verdict is queued (64 at most, one entry per pair), and `townPickJobTick` (tick(), after the admin
  nav job and never in the same tick as one) runs ONE queued search at a time, resumable, 3 ms per
  engine tick (`TOWN_PICK_SLICE_MS`), at most 400 slices, and no slice on a tick whose body already took
  15 ms (`skippedBusy`). Round 6: the search's two end floods (up to 30 000 cells each) are built in a
  slice of their own and pinned in the reach cache for the rest of the search, so no search slice pays a
  cold end flood (one live slice took 18.5 ms); a slice over 5 ms is counted (`slowSlices`) and logged
  once a minute (`[TOWN_PICK] slow slice us= phase=flood_from|flood_to|search settles=`). It is an
  admin-style search (forGuid 0: no
  just-used portal, no level doors, no blacklist; no negative cache) with a settle cap of 12288
  (`TOWN_PICK_MAX_SETTLES`; the planner's 4096 stopped Arator -> Ankrahmun one hop short of the z8
  temple, and it is why the issue saw Darashia as NO-ROUTE: with the higher cap Darashia routes too,
  592 tiles against Ankrahmun's 488). Only a clean "no" is cached as NO (`lastZPlanCleanFail_`: the
  search ran out of portals, not time or settles); a settle-cap or slice-limit miss is cached as
  unknown for 10 min (`capMiss`, `[TOWN_PICK] search undecided ... why=settle_cap|slices`). Verdicts are
  cached per floor component and town for 30 min and dropped at every graph rebuild (which also drops
  the queue). `/cavebot townpick x,y,z` plans synchronously, admin-style, so it shows the true verdict.
  The planner never uses the Krailos step, so from Krailos' own streets the temple shows `19@9:NO`;
  within 120 tiles nothing asks the planner, so it does not matter there.
`findNearestTown(pos)` (house, shrine, NPC visit, fishing, party anchor, stranded recovery, admin
teleport) uses the same rule without planning: the table plus cached verdicts, straight when unknown.
Offline twin: `botnavsim townpick --dump WORLD --pois data/bot/authored/city_pois.csv (--at x,y,z |
--batch FILE) [--plan] [--settles N]` (batch line `tag<TAB>x,y,z[<TAB>huntTown]`; its temples are the
POI anchors). On `p341_world.bin`: the middle patrol waypoint of the 237 enabled hunts -> 31 reach
overrides, every one routed by the planner; 63 city POIs and 360 street tiles round the 19 temples
(z6-z8) -> 0 overrides, Krailos' z7 streets included. Arator's tile resolves to Ankrahmun (12 hops,
est 488) ahead of Port Hope (516) and Darashia (592). Telemetry: `[TOWN_PICK] bot= at= straight=id:name
chosen=id:name why=hunt|reach site=step|sync est= hunt= state=` once per change per bot when the pick
is not the straight one; `[TOWN_PICK] 5m picks= hunt= reach= noalt= failSafe= kept= keepRefused=
switched= logged= queued= queueFull= waiting= plans= planNo= capMiss= unclean= slices= maxSliceUs= rebased=
rebasedMax= queue= cache= overriding= table=`. #410: a verdict is cached per (floor component, town) but
was measured from the first requester's tile, so a big component handed every tile that origin's number
(Port Hope `est=292` from (32973,32613,7), 379 tiles from its temple, where the route is 404). The cache
now keeps the plan's first portal (`entry`, the anchor when the plan has no hop) and the rest of the chain
(`tail`); every read re-bases it: `est = cheb(tile, entry) + tail`. `rebased` = reads that moved >= 20
tiles that way, `rebasedMax` the largest move. `townpick x,y,z` prints the re-based value and the
planned one as `(planned N)` when they differ; `[TOWN_PICK] reach table: components= edges= scripted=1/1 towns=` at every
graph load. `/cavebot townpick` (status), `townpick on|off` (A/B; off = straight-line picks, resets on
engine load), `townpick x,y,z` (the pick at a tile, its allowed towns and cached estimates: a number,
`NO`, `queued`, `unknown` = cap / slice miss, `?` = not asked), `townpick x,y,z route [town]` (the
admin plan's hops to the chosen or given town's anchor: kind, leg and jump of each portal; a teleport's
jump is why an estimate can be below the straight-line distance, e.g. the Asura Palace teleport
(32962,32673,2) -> (32814,32754,9), 148 tiles, towards Port Hope). Offline: `botnavsim townpick --why
TOWN` prints the table's portal chain to a town, `--pairs` plans every pair the table allows. The 60-s `[TOWN_POS]` mismatch counter
reads `findNearestTown`, so it follows the same rule.

**A fight mid-journey** (#301). A travelling bot attacked by a player goes COMBAT/FLEEING like any
other; when the fight ends it goes back to TRAVELING with the journey it had (the same arrival POI,
arrival target, docks and journey clock), not to HUNTING/IDLE. The walk phases re-plan from where the
fight left it; `at_boat` walks back to the dock first if the fight moved it away. A bot that hit back
is PZ-locked and waits the lock out where it stands (at most `pzLocked` + 30 s), instead of the
`pz_abort` a fresh lock gets. The virtual twin does the same for a fight carried into hibernation.
`[TRAVEL_RESUME] bot= after=fight side= fight_s= dest= phase=a->b arrive= dest_poi= src_poi= journey_s= pz_hold=`
per resumed journey, plus `pz_hold=done|expired` lines. `[TRAVEL_STATE_LOST]` (warning, rate-limited,
`total=`) means a travelling bot reached its handler with no journey clock: its travel state was erased
outside the journey's own ends. It should stay at 0. Status/heartbeat text is read-only.

**A journey from a town without a dock**. `startTravel` from a town with no travel
position (Laguna Islands / Bounac, ...) first walks a recovery route home (`findNearestRecoveryRoute`,
`[TRAVEL_RECOVERY] bot= from_town= dest= script= via_town= resumes=`). When that route ends (live
`doHuntLeaving`, or the virtual LEAVING twin) the journey starts again from the town it reached:
`[TRAVEL_RESUME] bot= after=recovery side=live|virtual town= dest= resumes= action=resumed|arrived|gave_up|no_dock`,
at most 2 resumes per journey (`TRAVEL_RECOVERY_MAX_RESUMES`). Before, the bot went IDLE with
`travelDestTownId` still set: an event TOWN leg waited on it for good (8+ min at Liberty Bay), a plain
journey was dropped by the next reroll and never arrived. Watchdog for every other path that leaves a
journey behind: an awake bot IDLE/DWELLING with `travelDestTownId` set, not in a fight, for 60 s is
resumed (or cleared when it has arrived, has no dock, or fired more than twice on that journey):
`[TRAVEL_STALL] bot= state= town= dest= phase= idle_s= fires= action=resume|clear total=` (warning).
Target: 0 lines; each one names a path that drops a journey without ending it.

**A journey started away from town**. `walk_to_boat` walks the source town's `*~boat` /
`*~carpet` city route, which starts at a POI in that town. A bot that starts the journey somewhere
else (a hunt's spawn, a mountain, another island its town was synced to) used to loop: the route
ended short on its first call (`[ROUTE_TOOFAR]`, more than 200 tiles from the route) or after skipping
waypoints it could not reach from another floor (`Z-REDIRECT` / off-floor skips), the dock check
failed, and a new route was asked for on the same tick, every walk tick until the 5-min journey
timeout dropped the bot at the temple and lost its hunt. Now a route that ends more than 3 tiles from
(or on another floor than) its last waypoint is one rung of a bounded ladder, at most 3 per journey:
- **retry** (1st short end, the route had moved the bot): ask for a route again, as before;
- **walk** (1st short end, the bot never got onto the route, its first waypoint ≤ 100 tiles and ≤ 6
  floors away): walk to that waypoint (`goToWithDoors` on the floor, `planScopedWalk` across floors,
  like the #287 travel walk-in), then the same route from there. Bounded to 60 s and 6 walks in a row
  that do not start;
- **rescue**: the source town's temple by the watcher-hidden rescue jump (#104), then the route from
  the temple. The town, docks and destination stay the journey's own;
- **fail** (3rd short end, or a second one after the rescue): board from where the bot stands (the
  no-dock fallback). The journey and any pending hunt go on.
The virtual twin needs none of this: it snaps from waypoint to waypoint and has no 200-tile guard, so
its route always completes. Telemetry: one `[TRAVEL_LOOP] bot= step=walk_to_boat tries= at= head= gap=
dz= moved= route=src>dst town= dest= -> retry|walk|rescue|fail why=too_far|aborted|off_floor|skipped
total=` line per short end; `bridge=arrived|nopath|timeout|superseded|stale ... -> replan|rescue|fail`,
`rescue why= from= temple=`, `fail ... -> board_in_place` (warning), and `result=at_dock|timeout tries=`
when a journey that had a short end reaches the dock or times out. A journey that hibernates with a
short end behind it (or a bridge walk running) is handed to the virtual twin, which has no ladder, so
`hibernateBot` closes it with `result=hibernated tries= walked= rescued= bridge= journey_s= town= dest=
at=` (#392; a woken bot starts a fresh ladder, the 5-min journey timeout still bounds the whole
journey). Acceptance: at most 3 "City route to boat complete" cast lines per bot per journey;
`result=timeout` with `tries>0` should stay at 0; every `rescue` line is followed by a `result=` line
for that bot.

---

## 4. Liveness — awake vs. hibernate

To keep CPU flat with many bots, bots that no one can see **hibernate** (frozen,
out of the tick loop) and **wake** on demand.

- **Wake triggers:** a real player or cast viewer comes near, a viewer clicks the
  bot in the cast list, or someone PMs the bot. Waking can include an off-screen
  walk-in / login "sparkle" so it looks natural.
- **Asleep is still online:** the engine marks a bot as away before it takes it off the map
  (`Game::setPlayerAway`). Nobody is told that it logged out or in, VIP lists show it online, and it gets private
  messages. Exiva does not find it: it is not on the map. A real logout (time of day, bed, `/cavebot <bot> inactive`)
  is told as for any player, also when the bot was asleep.
- **Density cap** (`botDensityCapEnabled`, default on) limits how many bots wake
  near a player so crowds don't balloon. Real players and cast-watched bots form
  an anchor cluster (`botDensityAnchorClusterRadius`); per cluster the inner /
  mid / outer rings (`botDensityCap{Inner,Mid,Outer}Radius`) cap wakes at a
  **percentage of `botPlayersOnline`** (`...LimitPct`). Party cascades are exempt.
  Set `botDensityCapEnabled = false` to wake freely.
- **Wake floor rule (#260):** the two distance wakes (the Lua monitor's 100-tile ring and the
  teleport burst) are z-aware: a surface anchor (z <= 7) wakes only surface bots, an underground
  anchor only bots within +-2 floors (the client's own view rule, so every visible bot passes).
  Keep-awake stays z-blind, so nothing already awake vanishes. A/B switch `/cavebot wakez
  on|off|status` (default on, back to on at every engine load). Telemetry: `[WAKEZ] burst ... cand=
  zskip=` per real-player teleport, and `wakez= zheld=` (distinct bots the rule kept asleep in the
  last 60 monitor ticks) on the `[BotHibernation] N bots:` line. With `off`, both still count.
- **Refused hibernate asks back off (#516):** the Lua monitor asks an awake bot to hibernate once its
  30 s hysteresis is over; the engine may refuse (in-view guard, trade, NPC talk, cast viewer, pin,
  guild-assist hold, a scale-test keepawake, ...). Whatever the reason, a refused bot is still asked
  every tick for the first 7 s of its refusal streak (the NPC-talk defer needs that), then after a
  delay that doubles per refusal (1 s, 2 s, 4 s ... capped at 30 s). The streak ends when the bot
  hibernates, a real player comes near, or it is seen hibernated. Refused asks also count toward a
  25-asks-per-tick cap. Constants at the top of `bot_hibernation.lua` (`REFUSE_*`,
  `MAX_ASKS_PER_TICK`; `REFUSE_BACKOFF_ENABLED = false` = measure-only). Journal, every 60 s:
  `[HIB_REFUSE] window= backoff=on|off asks= refused= hibernated= skipped= capped= streaks= waiting=
  refusedPerMin= threshold=300 top=<bot>:<n>,...`; above 300 refused/min it ends with
  `ALERT=refusals_over_threshold`. Measured 2026-12-10, nobody online: 0 after boot; the boot burst
  is 7-227 refused in its first minutes (party supports held until their leader's cascade, NPC talk).
  **#386 landing re-check:** the rule is also applied to the wake's LANDING when `chooseWakePosition`
  puts the bot on another floor than it was on (a route walk-back to an upstream node, the temple
  fallback; seen: a Thais burst woke Tarl Welch on z8 under a z7 anchor). A landing that fails it is
  undone (tile reservation, route-index rewinds) and replaced by a free safe tile on the bot's own floor
  (its virtual tile, then rings 1-5; off every screen while the in-view guard is on); with none the wake
  is held for 5 s (the virtual life goes on). A DB-load wake (pool miss) has its Player already in the
  world, so there it keeps the landing instead of holding. In-view walk-in plans are exempt (their
  cross-floor staging walks in on purpose), as are explicit, roam and cascade wakes. Telemetry
  `[WAKEZ] landing-reject path= bot= virtual= landing= anchor=burst@(..)|prox(n=) -> alt|hold|kept (..)
  totals: reject= alt= hold= kept=`, and `landing reject= alt= hold= kept=` on `/cavebot wakez status`.
- **Proximity weighting** biases hibernated bots' next task/location toward where
  real players are, so the world fills in around players rather than emptily.
  **#303 camera budget:** a cast-watched bot (any cast camera, incl. the harness's synthetic ones)
  attracts at most 20 distinct bots per 10 minutes; past that the bias ignores it for bots it has
  not drawn yet. Real players are uncapped, and with `wakeproximity off` cameras attract nobody.
  Wakes, visibility, density caps and roam still see every camera. `/cavebot proxcam on|off|cap
  N|window S|status` (resets at engine load). Telemetry: `[PROXCAM] full ...` when a camera's
  budget fills, `[PROXCAM] summary ... drawn60s= full=` every 60 s, next to `[PROXBIAS] summary`
  and `[PROXBIAS] hib_by_town(top8)` (the per-town hibernated histogram that shows the pull).

### 4a. In-view guard (#275): nobody pops in or vanishes on a watched screen

Runtime switch `/cavebot inview on|off|status` (default **on**, back to on at every engine load; not a
config.lua key). `off` restores the pre-#275 model; the counters below run in both arms, so an A/B
compares the same numbers on the same binary. "Seen" = the exact client viewport (`botVisibleFrom`,
±floors underground, surface cannot see below 7) of any anchor (real player or cast-watched bot).

**Wake.** An ambient wake (Lua proximity loop, teleport burst, roam, and their party cascades) of a
bot whose position an anchor can see (+2 tiles) is handled in this order:

| case | what happens | counter |
|---|---|---|
| seen only by a *fresh* anchor (appeared or jumped < 1.5 s ago: login, camera login, teleport, floor change) | materialises in place, no effect: it arrives with that viewer's map load, like the teleport burst always did | `fresh` |
| TRAVELING, phase `teleported` (just off the boat/carpet) | materialises on the dock with the travel teleport effect | `boat` |
| on a route (hunt patrol/leaving/travel-to, Adventurer's Stone, any city route) | placed on the nearest off-screen route NODE behind it (≤24 tiles, index rewound) and walks in | `walkin route` |
| IDLE / plain DWELLING / hunt patrol, leaving, travel-to | placed on the nearest off-screen tile it can walk from (same-floor BFS, ≤24 tiles), then walks back to where it was; a dweller resumes its dwell there, an IDLE bot on its way somewhere carries on. #312: if the bot's whole floor is on screen (a pier, a depot storey, the Venore temple hall), the BFS goes on across walk-on floor changes (`findInViewStagingTileZ`, ≤2 floors, including the stair the bot's virtual tile is on: the Venore temple hall's only exit) and the walk back is the planner's | `walkin stage` (`stageZ=` cross-floor) |
| HUNTING PREPARING / RESUPPLYING (#312), and a patrol/leaving/travel-to bot that could only be staged on another floor | **phase walk-in**: staged like the above, but keeps its state and phase. `doHunting` first walks it back to where it woke (`tickInViewPhaseWalkIn`, ≤90 s), then the phase resumes from that tile (the prepare/resupply clocks do not count the walk) | `phase=` (`arrived=` / `abandoned=`) |
| TRAVELING, any other phase (`walk_to_boat`, `at_boat`, `walk_from_boat`, `walk_to_shrine`, `cross_shrine`, `arrived`) with no off-screen route node behind it (#287) | **travel walk-in**: placed on the same kind of off-screen staging tile, but stays TRAVELING in its phase. `doTraveling` first walks it back to where it woke (`tickInViewPhaseWalkIn`, ≤90 s), then resumes the phase from that tile, so the journey goes on as an unguarded wake would have resumed it. An `at_boat` bot greets the captain again on arrival. Sub-switch `/cavebot inview travel on\|off` (default on; off = held, the #275 model) | `walkin travel` (`arrived=` / `abandoned=`) |
| a bot in a room no walk leaves off screen (#315): the Thais Adventurers' Guild (reached only by the Adventurer's Stone), or any room a map teleport leads into | **teleport arrival**: it materialises on the teleport's landing (the stone's (32210,32300,6), or the destination of a map teleport whose source tile no anchor sees; a free neighbour if someone stands on it) with the stock teleport effect, which is exactly what a stone/teleport user looks like, then walks back to where it was (IDLE/DWELLING, staged kinds). An Adventurer's Stone trip with no off-screen route node behind it restarts its trip from the entry instead (phase 0, route index 0, fresh dwell, new trip budget): a new visit, as far as anyone watching can tell. One arrival per landing per 6-15 s, so a room's held dwellers trickle in; while the gap runs the offer is held (`cool=`). Never for a party cascade member (the gap could not be kept across a party) | `tparrive=` (`cool=`), `[INVIEW] wake tparrive via= ...` |
| anything else (house/shrine/fishing/spar/bed, party assembly), or no off-screen staging tile on any floor | **held**: the wake is refused, the bot stays hibernated (as invisible as before), its virtual life goes on, re-offered after 5 s | `held` |
| party cascade member | staged like the above (cross-floor included) | `walkin cascade` |
| a party-hunt support offered on its own (state PARTY; the Lua loop offers each bot alone) (#315) | its own wake co-wakes the party, so it is planned the cascade's way (staged like a cascade member) instead of held as an unplaceable PARTY bot; the row below still holds the whole party when another member cannot be placed | `walkin stage`, `partyOwn=`, `walkBack=party-own` |
| a party bot whose co-wake would pop a member in (#312) | the cascade cannot hold a member alone (a party is never split), so the **initiating** wake is held instead: before it, every hibernated member an anchor can see must have an off-screen walk-in. The whole party stays hibernated together and is re-offered after 5 s | `held`, `cascadeHeld=` |

**Landing re-check (#312).** `chooseWakePosition` can still move a bot after the guard approved its
tile: an unsafe virtual tile is replaced by a route walk-back node, a near-tile ring or the temple, and
an occupied plan tile by a ring spread. The landing is now chosen while the bot is still in the
hibernation pool; if a (non-fresh) anchor can see it, the wake is re-planned from that landing (the
bot walks back to it) or, with no off-screen walk-in, held like any other. Counters `landing=N(held=M)`.

Explicit wakes (camera login by name, `/cavebot <bot> wake`, pins, bed timers) are never held; an
in-view one is counted `popinExplicit`.

**Hibernate.** `hibernateBot` refuses a bot an anchor can see (+2 tiles), and a party leader whose
cascade would take an on-screen member, unless the caller is explicit (`<bot> hibernate`, `hibernateall`,
which skips visible bots itself, and bed sleep, which is a logout anyone may watch). The Lua hysteresis
already only hibernates bots 100+ tiles from every anchor, so in practice this catches the leader
cascade. **#386 NPC dialogue:** an ambient hibernate (not admin/bed/hibernateall, not the party cascade)
of a bot that an NPC within 4 tiles on its floor is interacting with is deferred, then let through.
#410: the defer ends when the NPC's reply has fired, not on a fixed 3 s (round 7: 55 of 81 defers ran the
full 3 s, because an NPC keeps its focus long after replying): at least 1.2 s from the first refusal and
until 2 s after the bot's own last say (`s_botLastSayMs`, written by `botSayLocal`, which every engine say
goes through; the SayEvent is 1 s, a message table at most ~1 s more). The cap (now 6 s) only bounds a bot
that keeps talking. NpcHandler:say answers 1 s later by player id and the npclib
never cancels that reply, so a bot removed in that second produced `[error] [<npc> NpcHandler:say] -
Player parameter for npc '<npc>' is missing, nil or not found` (boat captains: hi / destination / yes).
Telemetry `[NPC_TALK] hibernate deferred bot= npc= path= at= lastSayAgo= total=`, `... released after=ms
why=reply_fired|no_say lastSayAgo= total= of deferred=` and `... defer-expired after=ms (reply still pending,
lastSayAgo=) total= of deferred=`. Acceptance: `defer-expired` <= 5 % of `deferred`, 0 NpcHandler:say errors.
**#420 away defer:** a bot that has LEFT the NPC's view (an NPC ride's board fallback teleports it to the
far dock in the same tick) used to hibernate before the captain's queued reply fired (round 9: 3 errors,
7 of 21 defers with no released/expired line). `botSayToNpc` now records the NPC that held the dialogue
(`s_botNpcDialog`); with no NPC in range, that NPC (if it still exists) defers the hibernate for 5 s after
the bot's last NPC-channel line (`NPC_TALK_AWAY_REPLY_WINDOW_MS`; the observed replies came 4.0-4.1 s
after it), inside the same 6 s cap. Every `[NPC_TALK]` line now carries `via=near|away`.
**#429 every defer ends in the journal:** round 11 left 14 of 21 defers without an end line. Besides
`released` and `defer-expired`, a defer now ends with `[NPC_TALK] hibernate cleared bot= guid= npc= after=ms
why=npc_done|no_ask|refused|bypassed:<path>|gone lastAskAgo= lastSayAgo= via= total= of deferred= (released=
expired= open=)`: `npc_done` the next ask found no NPC holding the bot (hibernate goes ahead), `no_ask` the
hibernate asks stopped for 1.5 s (the bot stayed awake), `refused` they kept coming but an earlier guard
(in view, trade, pin) refused them, `bypassed:<path>` an explicit path or the party cascade hibernated the
bot past the defer, `gone` the bot left the engine (1 s sweep in `doPopulationManagement`). Acceptance:
`deferred` = `released` + `defer-expired` + `cleared` (+ the `open=` of the last line). The population scheduler never logs out a bot on screen. Rescue teleports were already hidden
(#104). #312: a bot is never its own anchor here (a camera bot stays in the anchor list until the next
refresh after its viewer leaves), and a deferred rescue whose landing is on screen is no longer flushed
onto that screen on the way out: it is applied off-world (`bot.currentPos` = the landing, the body leaves
from where it stands, `[RESCUE_TP] done ... how=offworld(hibernate)`, counter `rescueOffWorld=`). Before,
a bot stuck far away appeared on the temple an anchor was watching and vanished in the same tick. An awake bot boarding a boat/carpet by the engine's own board shows the NPC-travel teleport
effect at the dock and on arrival.

**Telemetry.** `[INVIEW] wake popin|walkin|held ...` and `[INVIEW] hibernate vanish|refused ...`
per event (held/refused rate-limited per bot), and a 60 s `[INVIEW] guard=on window=60s anchors=N wake
popin= popinExplicit= fresh= boat= walkin route= stage= cascade= held=(bots= episodes=) ... | hibernate
vanish= vanishExplicit= refused= cascadeRefused= | deactivateSkipped= boardFx= | visible avg= max= samples=`
line while an anchor is online. `visible` is a census every 5 s of the awake bots inside any anchor's
exact viewport (cameras themselves excluded): it answers whether a hub looks emptier with the guard on.
A travel walk-in logs `[INVIEW] wake walkin kind=travel ...` and then `[INVIEW] travel walkin
arrived|timeout|nopath|dropped ...`; a phase walk-in `kind=phase` and `[INVIEW] phase walkin ...` (#312).
The 60 s line ends with `| landing=(held=) stageZ= phase=(arrived= abandoned=) cascadeHeld= rescueOffWorld=`,
and holds that are not about the bot's own tile log `[INVIEW] wake held ... reason=landing|cascade`. #315 appends
`| tparrive=(cool=) partyOwn= test= stagePlan=(fail=) stagePlanZ=`. **Counter semantics (#315):** `stageSearch=N(fail=M)`
and `stageZ=` now count REAL wakes only: N = walk-ins the staging search placed off screen (counted when the bot
materialises), M = real wakes whose search found no off-screen tile (a hold, a cascade member, a teleport arrival),
`stageZ` = those N that went cross-floor. Before #315 they also counted the plans of wakes the density cap then
refused and the party pre-check's member plans; those per-plan numbers continue as `stagePlan=(fail=)` /
`stagePlanZ=` for comparison with older windows. Held lines now carry `adv=0|1 tp=none|cooling`.

**Teleport-only rooms (#315).** `/cavebot inview tpscan [x,y,z [radius]]` floods (the staging rules, 40 tiles,
10 000 tiles) from every map-teleport landing and the stone's, and lists the landings whose flood is closed: a room
only a teleport reaches (`[INVIEW] tpscan closed landing= via= tiles= landings=`, plus a summary). Rooms whose only
walk-out is a door also show as closed (the flood does not open doors, like the staging search).

**Test hooks (#315).** `/cavebot inview test ...` offers a forced AMBIENT wake (the guard runs exactly as for the
Lua loop, even for a pinned bot; it passes `wakeproximity off`, the settle window, the density backoff and the cap).
Names split on `;` (or `|`); party-hunt bots are refused (the cascade would wake the party). Each bot logs
`[INVIEW] test mode= bot= virtual= seen= stale= woke= now= walkin=`, then the usual `[INVIEW] wake ...` line.
- `test phase [resupply] <x,y,z> <bot>[;...]`: a HUNTING bot (`/cavebot <bot> hunt <id>` first) is hibernated if
  awake, placed (virtually) on a free safe tile at/near x,y,z and set to PREPARING (or RESUPPLYING), then offered
  the wake: the #312 phase walk-in at a depot-storey hub (Kazordoon: stand on the depot storey, give a tile on your
  screen). Expect `kind=phase` and later `[INVIEW] phase walkin arrived`.
- `test landing <x,y,z> <bot>[;...]`: #312 case 1. A plain IDLE/DWELLING bot is placed on an UNSAFE tile off every
  screen within 6-20 tiles of x,y,z whose `chooseWakePosition` landing (dry run) IS on screen, then offered the
  wake. Expect `[INVIEW] wake landing replan` (or `wake held ... reason=landing`), never `wake popin`.
- `test at <x,y,z> <bot>[;...]`: the virtual tile only (state kept), e.g. an Adventurer's Stone dweller in the
  guild with an anchor inside: expect `[INVIEW] wake tparrive via=adventurers-stone`. `inview status` prints the same since the last switch; switching closes the period with an
`[INVIEW] ... window=period` line. Acceptance with the guard on: `popin` and `vanish` ~0.

### 4b. Persistence over a restart (#284, #283)

**Positions.** A hibernated bot's position is the virtual sim's; its pooled Player only knows the tile it
hibernated on. Every 60 s (`POSITION_FLUSH_PERIOD_MS`) the engine hands every hibernated bot's position to
`BotPositionStore` (`src/database/botpositionstore.*`, in the executable): rows equal to the last committed
one are skipped, the rest go to the bot-DB worker as `UPDATE players ... CASE` statements of at most 100 rows;
a flush is refused while the previous one is still queued. While a bot is hibernated the flush owns
`players.posx/posy/posz` and a Player save of it leaves them out; awake, its Player save owns them and the
flush never touches the row (generation per hibernation + in-flight set + `SaveGuard` in `savePlayerFirst`,
reasoning in the header). After a crash a hibernated bot restores at most one period behind. Graceful
shutdown: `saveAllStates` flushes all rows through the same FIFO worker and waits (<= 5 s).
`/cavebot posflush [status|on|off|now|dump [n]]` (switch resets to on at engine load). Telemetry, one line per
period: `[POS_FLUSH] 60s on= runs= flushes= overlap= candidates= unchanged= queued= written= maxRows= stale=
busy= failed= drift= stmts= dbMs= dbMsMax= queueMsMax= dispUs= dispUsMax= savesKept= saveWaits=
saveWaitMsMax= saveTimeouts=`; shutdown `[POS_FLUSH] shutdown rows= ms= ok|FAILED`. Acceptance: failed=0,
saveTimeouts=0, drift=0, overlap=0, dispUsMax < 5000, dbMsMax < 250.

**Player rows: balance, items, experience (#423).** A wake reads the hibernation pool, never the DB, and the
stock save points miss a bot: `Player::onRemoveCreature` skips the hibernate save (perf, fb190f257), and the
server/shutdown save (`SaveManager::saveAll`) walks `g_game().getPlayers()`, which a hibernated bot is not
in. Before #423 a pooled bot's trades, loot and purchases therefore reached `players.balance` /
`player_items` only at a logout that never came, and were lost on every restart; a deactivated bot was
re-loaded from those stale rows in-process. The engine now saves a bot's Player itself, only when its
fingerprint (bank balance, experience, a hash of every inventory item's id + count) differs from the last
save it knows of (boot load, a DB re-load, its own save): at **hibernate** through the save queue (an online
bot's save always runs on the thread pool, never the dispatcher), at **deactivate** (`deactivateBot`, and
`forceDeactivateBot`: `/cavebot <bot> inactive`, debug isolate) synchronously like a real player's logout, and at **shutdown** (`saveAllStates`, before the stock `saveAll`) for the pool.
Crash contract: what changed since that save is lost. Telemetry `[BOT_SAVE] hibernate|deactivate bot= [site=]
why=bank|exp|items|no-baseline ...`, `[BOT_SAVE] 60s hib= hibClean= deact= deactClean= deactMsMax=`, `[BOT_SAVE]
shutdown pooled= saved= clean= failed= ms= msMax=`. Acceptance: a bot that traded and then hibernated shows
`[BOT_SAVE] hibernate ... why=...items` and its DB rows match within seconds; shutdown failed=0; no DISP_SLOW
increase vs baseline. After a `/cavebot reload` the baseline is the live Player, so anything unsaved from
before the reload waits for the bot's next change (whose save writes the whole Player).

*Boot-time changes are not saves (round 11).* `activateBot` runs `equipBot` through
`equipBotKeepingSaveBase`: when the Player matched its baseline before, the baseline moves past the
activation's wipe + re-seed (counted as `rebase=` in the 60 s line). `bot_market_funding.lua` (~30 s
after boot) sets every awake bot's bank and writes the raw SQL for all, then calls `Game.botCommand("_global",
"savebase bank <gp>")`: the engine gives the hibernated bots the same balance in memory and moves the
bank baseline (`[BOT_SAVE] funding bank= awake= pooled= rebased=`). Acceptance: a boot shows `rebase=` ~ the
activated bots, one `funding` line, and ~0 `[BOT_SAVE] hibernate` lines that are not from a real change.

*A bot's inventory is seeded and temporary, by design (#426 owner decision).* Bots never persist their
inventory: they would run out of storage, so they carry temporary seeded items (the same idea as the
temporary shovel/rope/gem items) and the bank is reset at boot (`bot_market_funding.lua`, 100 kkk). On
every `activateBot` (boot/restart, population re-activation, re-activation after a deactivate, a party
conscripting an inactive bot) -- NOT on a wake from the pool and NOT on the reload re-activation
(`preserveBackpack`) -- `equipBot` (bot_data.cpp):
- equipment slots head/armor/legs/feet/weapon/shield/backpack (+ monk amulet): an item whose id differs from
  the `equipment.csv` row for the bot's level/vocation is replaced; a matching one is kept;
- ring: the active dwarven ring 3099; quiver: 100 diamond arrows when empty;
- **the main backpack is destroyed with everything in it** and re-seeded with two bags, so 18 of its 20 slots
  stay free for loot and rewards: the gear bag with 5 runes (avalanche, great fireball, sudden death,
  magic wall, paralyze; charges never consumed) and 8 Lasting Exercise weapons (14400 charges), and the supply
  bag (fishing rod, worm, blank rune, every bot food, two potions for the vocation/level, the signature
  conjure). `findRuneInBackpack` looks for those five runes in the inner bags too, for any other rune only in the
  backpack itself. A kept backpack from before keeps its runes and weapons loose. Shovel, rope and pick are not
  carried: a bot uses a temporary one;
- untouched: ammo slot, depot / inbox / stash.
The #423 saves keep a bot's state (bag, bank, experience) across hibernate/wake, deactivate and shutdown;
a later activation then re-seeds the bag, by design, so goods a bot bought or looted are gone after it.

**Adventurer's Stone trip.** `bot_state_persistence.adv_trip` (`database/bots/27_bot_state_persistence_adv_trip.sql`; the
engine logs `[ADVSTONE] persist column=0|1` once per load) holds the trip of a bot that was on it at
shutdown. `activateBot` resumes it when the bot is still on the island (`[ADVSTONE] restart resume ...`,
else `restart drop reason=parse|route|town|not_on_island`); without a saved trip an island bot is still sent
home (`exit reason=restart_orphan`). Acceptance: `[ADVSTONE] shutdown saved=N` then after the start
`restart resumed=` ~N and `orphan=0`.

**Boot warm start (#482).** A bot with no saved task logs in on its DB row's tile; on a fresh database
(the seed puts about half the bots on 15 temple tiles) and for every idle bot after a crash, that made the
whole population walk out of the same temples and depots together. Within `botBootWarmStartWindowSec`
(900) of the server process starting, `activateBot` gives `botBootWarmStartPct` (config.lua 60; engine
default 0 = off) of those bots a task already under way (`bootWarmStart`, bot_engine.cpp):
`botBootWarmStartHuntPct` (70) % are placed mid-hunt -- the hunt `virtualTryStartHunt` picks for them (all
its filters and reservations; `warmStart` enters a hunt in another town directly instead of sailing),
entered at a random patrol node (`botPatrolEntryIdx`) through `safeTeleportLanding` + `rescueTeleport`,
with 10-70 % of the hunt clock spent; the rest dwell 1-2 tiles from a random depot / shop / NPC / dock POI
of their town, mid-dwell. Never touched: restored bots, party members, pinned bots, bed sleepers,
Adventurer's Stone trips; a later scheduler or party activation never qualifies. At boot nobody watches;
`rescueTeleport` would stage a watched end off-screen anyway. Telemetry, one line per bot:
`[BOOT_WARM] bot= guid= kind=hunt script= wp= from= to= town= | kind=town poi= | kind=house (#492, §10) |
kind=none (wanted ..) totals hunt= town= house= miss=`. Acceptance on a fresh DB: hunt ~ 0.42 x, town ~ 0.11 x and house <= 0.07 x (#492: 40 % of the non-hunt share) the activated bots,
few `kind=none`, and `/cavebot botcfg` lists the three keys.

**AI states (#364 A).** Each persisted state is applied once: by `activateBot` when it activates the bot,
else by `restoreAllStates`. Its summary `[BotEngine] restoreAllStates: applied once each: via activateBot=N
here=M` prints on every boot, also when activation already used up every row (#386: that path used to
print only `no persisted states found`; it now adds the summary with `here=0`).

---

## 5. Combat, PvP & gang raids

**Self-defense** when attacked:
- Normal: ~50% fight back, ~50% flee.
- Outleveling the attacker (bot ≥ 2× attacker level, or damage < 5% max HP):
  mostly ignore (~17% fight), often after a token hit, then resume.
  The token hit (50% of ignores) is never lethal (#123): it takes
  clamp(attacker level / bot level, 3%..50%) of the attacker's current HP, +-25%,
  capped at half of it, once per engagement (`[PVP_IGNORE_HITBACK]` in the journal).

**When a flee ends** (`bot_fleecore.hpp`): when the attacker is dead, gone or without a protection-zone lock, and
also when the bot has not had them in view (same floor, 10 tiles) for 20 s, or after 5 minutes at the latest. The lock
alone used to keep a bot fleeing for as long as the attacker fought anybody else, retrying a path every tick. After a
failed path the next try waits 1.5 s. After these two ends the bot does not walk back to where the fight began; a hunting
bot goes on with its hunt. Asleep, the virtual twin ends the flee at once. Telemetry: `[FLEE_END] reason=
out_of_view|hard_cap|asleep after= pz=`, `[FLEE_STUCK]` (only at the 5 minutes). Test hook: `/cavebot fleetest <A>;<B>`
(both awake and pinned): B flees from A, who gets the lock.

**Vigilante** — on first sight of a player-killer, a per-PKer 5% chance the bot
decides to attack them.

**Random PK** — a small chance a bot turns aggressor against an eligible target,
going through the proper PvP pipeline (skulls, PZ, level limits).

**Gang raids** (`botGangEnable`) — bots can band into a roaming gang that
ambushes targets:
- `botGangTargetPlayers` (target real players), `botGangMin/MaxSize`,
  `botGangRecruitRadius`, `botGangVictimBand` (level band of valid victims),
  `botGangStageWindowMs` / `botGangScanCooldownMs` (timing),
  `botGangVictimCooldownSec` (per-victim cooldown so the same person isn't farmed).
- Odds are tunable separately vs. players (`botGangOddsVsPlayer`) and vs. other
  bots (`botGangOddsVsBot`); higher value = lower chance.
- `botGangWallChancePct`, `botGangParalyzeChancePct` add wall/paralyze tactics.
- `botGangRequireObserver` only stages raids when someone can witness them.
- Protection zones (#256, `bot_gangcore.hpp`): a raid member's approach (assembly and chase) only ends on
  a tile outside every PZ with the victim in sight; crossing a PZ is allowed (recruits often start in one)
  but costs extra. A member that still stands in a PZ stops attacking and steps out; after 10 s without a way out it
  leaves the raid. Every end of a membership is one `[GANG] member-exit ... reason=` line (`pz`,
  `stage_timeout`, `victim_pz`, `target_gone`, `unreachable`, ...); `[GANG_PZ]` times the stay. Acceptance:
  no `[GANG_PZ] inPzMs` above 10000 and no raid member without a burst or a reason. Offline:
  `botnavsim gangpz` (a run_suite gate, `NEW endsInPZ=0`).
- Combat movement (#352, `bot_chasecore.hpp`): a walk list is stored LAST STEP FIRST, so cut and scan one only
  with `keepFirstSteps` / `anyWalkTile` / `trimChasePath`, never `resize` or a forward loop. The hold band of a
  keep-distance bot ends at what it can hit from (`getHitReach`: vocation range, shortened by the weapon in
  hand): mage [3,3], bow paladin [3,5] in a hunt, spear paladin [3,3]. `[CHASE] 60s ticks= trims= oldEnd= oldHold=
  farHold= noPath= ekYields=`; acceptance: `farHold=0`. Offline: `botnavsim chasetrim` (a run_suite gate).
- Proportionality (#123): `botGangMinVictimLevel` (default 50) — no raid on a weaker
  victim; `botGangMaxLevelRatio` (default 4) — no raid when the strongest seated
  attacker is already that many times the victim's level (`[GANG] declined RAID ...
  reason=outleveled`).
- Squad tactics (#28): one **FOCUS** target per raid, held 2.2–3.8 s; a switch needs a
  candidate 30+ HP points lower, a stalled (no new HP low 10 s) or unreachable focus, or a
  defender hitting a squad mate (`[GANG] focus from= to= reason=`). **TRAP_TARGET** when the
  focus has ≤3 open escape tiles or ≤60 % HP: members wall escape tiles nearest-first on a 1.5 s
  per-bot cooldown and druids paralyze it (`[GANG] trap`, `[GANG] trap-wall`). **DISENGAGE** when
  the focus is unseen 20 s, the session passes 5 min, or half the squad is below 35 % HP / 8 %
  mana (`[GANG] disengage reason=unseen|session_time|squad_low`).

**Mana and potions** (#187, `bot_supply.cpp` `maybeNeedPotion`) — an awake bot's mana never
jumps to full. It rises only through potions, natural regeneration and spells: in the 200 ms heal
slot, ahead of `doHealing`, a sorcerer/druid/paladin below `botManaPotionPct` (70) drinks the
strongest mana potion its level allows (mana / strong 50 / great 80 / ultimate 130, ultimate for
mages only); a paladin whose HP is also below `botSpiritPotionHpPct` (70) drinks great (80) or
ultimate (130) spirit instead. A monk follows the paladin rule plus an HP line
(`botKnightHealthPotionPct`), and when MANA alone is the need it drinks the potion that restores the
most mana (#378): ultimate spirit (250-350) from level 130, not great mana (150-250) -- a level-1200
monk healing with exura gran tio (210 mana, 1 s) on great mana potions starved at 0-5 % for minutes;
its regeneration is 2 mana / 6 s (`[BOT_POTION] why=mana_below_line_most_mana`). #410: a paladin whose
need is mana only takes the same rule, so from level 130 it drinks ultimate spirit, not great mana.
`[PAL_POTION] 5m lvl130_mana_only sips= ultimate_spirit= great_mana= other=` (only in a window with such
a sip); acceptance `great_mana=0`. A knight drinks its health tier below `botKnightHealthPotionPct`
(60) — or below `botKnightHealthPotionNoSpellPct` (85) ONLY when its heal spell is unaffordable (mana
< 2x the cost of what `doHealing` casts first) — else mana / strong mana below `botKnightManaPotionPct`
(60). Knights cast exura ico / med ico from `botKnightHealSpellPct`
(88) HP (others 75), their attack spells and exeta res keep `botKnightAttackManaReservePct` (0 = none since
2026-12-09, was 50) of the pool, and exeta res fires only when an adjacent monster targets someone else. `[BOT_POTION]` carries
`manaPct= hpPct= why=hp_below_line|heal_unaffordable|mana_below_line`. `[BOT_MANA_DEATH]` logs the last mana % of every death. The drink goes through the
stock `potions.lua` action (real amount, blue sparkle, "Aaaah...", sound, empty flask) and the
server's potion exhaust, plus 0-`botPotionJitterMs`; the seeded potion is never consumed. A spell,
rune or heal the bot cannot pay for is skipped, not refilled, and an attack spell never spends the
pool below `botAttackManaReservePct` (0 since 2026-12-09, was 20: no vocation holds mana back for heals,
a bot drinks more potions instead). An "ultimate" AoE (an area attack spell
with own cooldown >= 40 s: exevo gran mas vis/flam/frigo/tera) is cast in PvE only on >= `botUltAoeMinMonsters`
(3) non-resistant monsters in its real area matrix, at selection and again pre-cast; a PvP fight (player target
or attacker, PK_ATTACK, PvP hit < 10 s) has no limit. `[ULT_AOE] cast` always (`players=N`), `skip` for watched bots (5 s). In PvP every area spell
counts ENEMY players in its area (the bot's player target, or a player attacking the bot / its leader /
a partner; never a partner, PZ or GM; in a human-led party defence only), so a lone player with no
monster near is a valid AoE target (`[PVP_AOE] cast ... players=N`); enemies are never "bystanders"
to `aoeClipsBystander`. A bystander refuses an AoE only if the server WOULD damage it: the guard asks
`Combat::canDoCombat` per player in the area (protection level, PZ/no-PvP, GM, Lua `onTargetCombat`: same
party never hit, secure-mode caster never hits an unmarked player; Expert-PvP area rule on expert-pvp), so a
bot-only party keeps full AoE with partners in the area (`[AOE_PARTY] cast ... partners=N`) and `[AOE_SPARE]`
(`secure=0|1`) names only a player who would really be hit. A refused AoE falls back to the single-target spell. **PvP splash** (the bot's target is a player; for
area ammo also a monster), same bystander rule: a chain spell (`CALLBACK_PARAM_CHAINVALUE`: `exori amp kor`, monk
`exori gran mas nia`) that could reach a bystander over any chain of creatures in sight is not an option, so the
next best attack is cast (`[PVP_SPLASH] kind=chain action=refuse`); and a shot with area ammo (diamond / burst
arrow) whose blast could cover a bystander, a miss landing beside the target included, is fired as a plain arrow,
at a monster as a crystalline arrow when the quiver holds diamond arrows: that matters on `retro-pvp` worlds, where
secure mode keeps an area hit off nobody, party members and raid mates included (`kind=ammo action=switch|keep|back`; 5 s per bot). The swap is per shot, inside `Player::doAttacking`
(`IBotEngine::pvpSafeAmmo`), with a transient arrow that never enters a container. Every ~`botFlaskDropIntervalSec`
(60, 0.75-1.25x) a bot carrying `botFlaskDropMinCount` (3) empties drops them at its feet (or an
adjacent sqm; litter guards: no house, no trash/mailbox/teleport/FC tile, depth caps; a corpse underfoot is
allowed; a tile WITHOUT empties is preferred, and (#474) when the bot has used them all up -- a bot standing
still for hours -- the next empties go onto the existing pile instead of staying in the bag; `[BOT_FLASK_DROP]
skip` when no tile fits). **#474 fish**: ambient fishing throws the catch (fish, northern pike, rainbow trout,
green perch) back into the water it fishes -- the water tile is a trashholder, so the fish vanish with the stock
blue splash -- at the session end and whenever the bag holds a per-bot 10..25 (`[BotFish] ... threw_back
fish=N why=session_end|bag_full`); fish that could not go back (ice fishing, an interrupted session) are dropped
at the feet by the same periodic slot as the empties from 5. With no tile at all, a bag past 50 empties / 20 fish
is emptied silently (bot inventories are temporary). Closed loop, always on, every 5 min: `[ITEM_DROP] 5m
checks= flasks dropped= piled= silent= fish water= dropped= silent= noTile= stuck= maxFlasks= maxFish=`; acceptance:
`maxFlasks <= 100` and `maxFish <= 40` in every window, `stuck = 0` (items counted but not removable: until
2026-12-26 one empty in the ammunition slot, where a bot without arrows gets it, blocked every drop). A woken
hibernated bot is credited the mana it would have regenerated unseen (full after
`botWakeManaFullSec`, 180 s). Journal: `[BOT_POTION]`, `[BOT_FLASK_DROP]` (cast-watched or
verbose bots, all with `botPotionLogAll`). `botManaPotionEnable=false` restores the old refills.

**Energy shield** (`utamo vita`, sorcerers and druids) -- in a fight, hunting or PvP, a bot casts it only at
**50 % health or less and more than 40 % mana**: the shield pays every hit with mana, so with little mana left it
would only cost the bot its last healing spells. Outside a fight it is one of the ambient self-casts, like haste or
light. Journal (debug): `[UTAMO_VITA] bot= why= fight=0|1 hp= mana=`; a `fight=1` line outside those two limits is a
bug.

**Loot nearby** -- one loot action opens the corpse the bot waited for and every other corpse it may open on
the 9 tiles around it, at most 30 (`LOOT_NEARBY_MAX`): the "loot nearby corpses" of the official client, which players
here have through `Game::playerLootAllCorpses`. Journal (debug): `[LOOT_NEARBY] bot= corpses=`; `/cavebot lootstats`
shows `sweeps=` and `mostAtOnce=`.

**Team hunts** -- in a team hunt of bots only, every bot opens bodies, not just the leader. `tickTeamLoot`
(`bot_partyloot.cpp`; who goes where: `bot_partylootcore.hpp`) keeps one list of bodies per team and runs once per
engine step, before the bots' own turns:

- **In passing:** whoever stands beside a body opens it with every other one around it (loot nearby, above), in fights
  too. No bot waits or turns round for that.
- **Walking:** the closest free bot goes, never two to the same body. The leader counts as one tile further away. A
  body beside one that somebody already walks to waits for that walk. Limits: `botLootRadius`, 8 tiles from the
  leader (`LEASH`), `botLootMaxWalkMs`; a body two bots could not reach is left alone.
- **In a fight, or while the leader gathers monsters:** only the druid and the sorcerer walk, at most 3 tiles, to a body
  with no monster within 2 tiles, with no monster on them, and with 3 s between two walks. The paladin and the monk
  open in passing. "Fight" lasts as long as a monster within 7 tiles and in sight attacks a member; one that the
  leader gave up on does not count.
- **Always first:** a retreat, floor changes, staying close to the leader, and healing: the healer stays within 7 tiles
  and in sight of the leader, does not walk while a member is below 70 % health, and rests 3 s after turning back.
- **Between two fights** the leader stands still while bots are on their way, at most 4 s (`Hold`), then goes on.

Teams with a real player, solo hunts and sleeping teams are unchanged. `botLootTeam = false` = only the leader opens
bodies. `/cavebot teamloot on|off|status|reset` does the same at run time, but keeps counting, for a comparison on one
server. Journal (debug): `[PARTY_LOOT] 60s arm= teamMin= bodies= opened= left= avgMs= p90Ms= by[...] ends[...]`: `avgMs`
and `p90Ms` = from the body to its opening, `left` = nobody of the team within 10 tiles any more, `ends` = why walks
ended. `sameBody` must stay 0. In a cast: `PARTY_LOOT: going to the body at ...`.

**Exiva chase** (every PK, not only raids) — once the target is off screen the bot
stops reading its position: it casts the real `exiva "name"`, turns the bearing into a direction
and walks 4–10 steps (a couple more legs on the same bearing while the 12 s per-bot cooldown
runs; 250 ms gap across all bots). An 18 s window, re-opened by every exiva that did not lose
ground, and 3 strikes end the chase; another floor within 100 sqm means a floor change
(`[GANG] exiva lost|cast|reacquired|giveup`).

**Fruitless fights and death loops** (#99, `bot_recovery.cpp`) — a fight (hunt, self-defense or
PK) in which no target reached a new HP low and nothing died for 60 s is dropped
(`[FRUITLESS] drop`): a monster type is avoided for 30 min and the hunt bot leaves along a
patrol waypoint the pathfinder accepts (`[FRUITLESS] leave`); a PvP fight walks back to the
pre-combat tile. Two deaths to the same creature type within 30 min avoid that type for 30 min,
mark both death spots (hunts patrolling within 10 sqm are skipped, live and virtual) and abort
the hunt the bot would resume after the respawn (`[DEATHLOOP] record|avoid|abort`).
Before any of that, a monster nothing the bot carries or casts can damage (#8, `botCanHurt`:
the auto-attack's physical or element part, or an attack spell it would cast, resist < 50) is
never picked, kept, lingered for, or attacked as a path blocker, and a leftover attack on one is
dropped: with chaseMode that attack is a follow that kept a knight glued to a Ghost (physical
100 %) for minutes. `[IMMUNE_SKIP] ... site=scan|target|linger|blocker|attacked|boxed` (once per bot
per 30 s, `skips=` counted in between).
Two follow-ups close the case where a bot it never fights walls it in (hunt 54: five Ghosts on
every free tile of a dead end, a knight there 10+ min with 65 `WP_RECOVER`). The patrol has no
"no progress" abort of its own (`globalTimeoutMs = 0`; its "stuck at waypoint" abort is only the
far-from-route sanity check), and before #8 the fruitless rule was the exit; skipped monsters
never start a fight, so it never fired.
- **Hunt filter** (`botHurtProfile` + `scriptTargetsHurtable`): the same rules at type level
  (`MonsterType` immunities + element map, no live monster). A hunt with a target type the bot
  cannot hurt is not offered (live `tryStartHunt` incl. the quest fallback, and the virtual
  `virtualTryStartHunt`, which reads the hibernated Player from `hibernationPool_`). Level gates and
  the town-agnostic pick are untouched; party picks are not filtered (a party has other damage).
  `why` reason `cant_hurt`, checked right after the level gates (the #406 `voc_mask` check runs before
  both, see §6c) and ahead of the reservation /
  spawn-group / quest-cooldown checks (#392: it is a property of the bot, not of the moment, so `why`
  shows it even while the hunt is taken; all checks are plain rejects, so the eligible set is the
  same in any order). A hunt **restored** from `bot_state_persistence` (restart, scheduler
  reactivation) goes through the same filter in `restoreSingleBotState`: a failing one is dropped
  before it is reserved (a reservation this bot already holds is released), the bot stays IDLE and
  re-picks in 5-15 s; `[IMMUNE_HUNT] restore-drop bot= hunt= phase= voc= lvl= weapon= -> repick`.
  With the current data a physical-only bot (a knight without an
  elemental weapon; a paladin before Divine Missile) loses hunts 54 and 1616 (Ghost: physical,
  earth, death, drown, lifedrain 100 %); a fire/ice/energy/holy source keeps them.
- **Boxed exit** (`immuneBoxNoteTry` / `immuneBoxExit`): every route-recovery try of a solo
  hunting bot in TRAVEL_TO/PATROLLING (`WP_RECOVER` walk, wp-skip-timeout, wp-skip-pathfail) with
  at least one adjacent monster it cannot hurt and none it can counts; tries from within 1 sqm of
  the first one form a streak (a 90 s gap starts over). At `IMMUNE_BOXED_TRIES = 8` tries and
  `IMMUNE_BOXED_MIN_MS = 60 s` the bot avoids those types for 30 min (like a fruitless fight) and
  aborts the hunt with reason `immune boxed`, which goes home by `teleportToTemple` without the
  recovery walk (the walk is what the box blocks; a party leader's team return as for other hunt
  failures). `[IMMUNE_BOXED] bot= voc= hunt= phase= tries= boxedSec= at= types= kills= -> abort`.
- `[IMMUNE_HUNT] 60s picks= excluded= virtual= boxed= byScript=id:n,... boxTracked= restoreDrop=` every
  60 s (`excluded` now also counts reserved scripts, since the filter runs first), and once per
  engine load `[IMMUNE_HUNT] scripts loaded= physicalOnlyExcluded= ids= unknownTargetNames=`.

**Resupply stalls** (#98, `bot_recovery.cpp`) — a RESUPPLYING bot that for 60 s neither moves a
tile nor changes its depot/shop step or route index, with nothing in flight (walk queue, walk
pause, floor change, depot/shop dwell, action-waypoint hold, bot-yield hold, team-return hold), is
recovered by the smallest step that works, 5 s apart: re-plan the leg, then the next stop (depot
leg -> depot done), then `finishResupplyAndReroll` (what the 5-min timeout runs; its teleports
are the watcher-hidden rescue). PZ lock, combat, the in-view walk-in and hibernation pause the
clock. The virtual twin unsticks states inherited at hibernation (step 1 with no dwell, step 2
with a stale dwell, steps 3/4). Journal `[RESUP_STALL] stall|resolved` (+`virtual=1`) and a
`[RESUP_STALL] 60s` counter line; acceptance: `resolved` keeps up with `stalls`,
`resolveMsMax <= 70000`.

**Oscillation** (#100, `bot_recovery.cpp`) — an awake bot walking toward a goal (HUNTING without
a target, TRAVELING) that bounces between the same 2 tiles 3 times (A B A B A B) or the same 3
tiles 3 times, without reaching a further waypoint/route index, logs `[OSC] detect` once per
episode (tiles, state, goal) and drops its walk and any floor change in progress, so the walk is
re-planned (the z-planner's anti-ping-pong memory stays). Fights, kiting, corpse looting,
fishing, IDLE/DWELLING (roam, house training, shrines, sparring) and PARTY are never counted.
Runs only when the tile changed. `[OSC] 60s moves= excluded= detect= skip=` counter line; acceptance:
`detect` under 1 per 1000 `moves`.
**Repeat = skip.** Dropping the walk does not help when the route itself sends the bot back (hunt
2078: 25 detections in 27 minutes at patrol wp 1). The third period-2 detection of the same two tiles at
the same waypoint (same script, phase and route/script cursor) within 10 minutes, and at least 20 s after
the first one, skips that waypoint (a SKIP in `[WP_RANK]` too):
`[OSC] skip ... x3 in Ns ... wp i -> i+1`, `skip=` in the counter line. A skip is a symptom: look at the
waypoint, do not raise the limit.

**Sparring** (#87, `bot_spar.cpp`, `botSpar*`) — two awake bots of a similar level
(`botSparLevelBandPct`) within 12 sqm of a depot POI form a real party (partners never skull
each other: `Player::onAttackedCreature` skips the skull/pz block for `isPartner`), trade capped
hits (4–8 % of max HP, never below 26 %) until one is below 30 %, heal each other back to 90 %
(exura sio, UH rune, else a UH-sized heal) and disband. Never a real player; per-bot cooldown,
no rematch for `botSparRematchSec`, at most `botSparMaxPairs` pairs. Hibernated bots simulate it
as a longer depot dwell. `/cavebot <bot> spar <otherBot>|stop` forces one (the only way for
pinned bots). Journal: `[SPAR] start|stop|heal|end` (+`virtual=1`).

**Force-logout on connection loss** (`forceLogoutOnConnectionLoss`) — a
**server-wide** policy (applies to real players too, not just bots): when a
client's connection dies — window closed, process killed, cable pulled — the
character is removed from the world **immediately** instead of lingering until
the `pzLocked` / in-fight timer runs out. Removal is identical to an admin
`/kick` (`removePlayer(true, true)`), so it bypasses the in-fight, pz-lock, and
NOLOGOUT-tile logout blocks. A *voluntary* logout (the client's logout button)
is untouched and still obeys the normal "may not logout during a fight" rule —
only a genuinely lost connection forces.
- Trigger is the connection being gone (`isDisconnected()` → `getIP() == 0`),
  checked once/second in `Player::sendPing()`. Bots never reach it — they have
  no client and `onThink` returns early before `sendPing`.
- Timing: **≤1s** for a clean socket close or crash; **~31s** for a silent link
  death (no FIN), bounded by the 30s TCP read timeout — that ceiling is global,
  not tunable from this feature.
- White-skull note: a **white skull is not persisted across _any_ logout** in
  stock canary (only red/black skulls are saved). So combat-logging while
  white-skulled drops the white skull — this is pre-existing behavior, **not**
  introduced here; the feature only removes the ~60s in-fight wait that
  previously blocked the logout.
- This is a **C++ key, not a `bot*` key**: default **off**, and it needs a full
  rebuild + restart to change — NOT `/cavebot reload` (see §13).

### 5y. Expert PvP (worldType `expert-pvp`)

The rules are the server's own (`ExpertPvp`, `src/creatures/players/components/pvp/`): which hand may attack whom,
the closed fist (secure mode off attacks the one player you target), walking through players, skulls and shared
frags. The bots follow them like any player; on the other world types this section does not apply.

**What the bots do** (`botpvp::decide` in `bot_expert_pvp.hpp`, applied by `botcompat::preparePvp`):

| fight | hand |
|---|---|
| self-defence, party follow | dove against its attacker, white hand for an ally's attacker |
| guild-war enemy | closed fist (a war attack leaves no mark, so no hand would allow hitting back) |
| guild assist | as self-defence, else yellow hand against any skulled attacker; never an unmarked player |
| vigilante | yellow hand |
| random PK | closed fist on its one target |
| gang raid | red fist |
| anything else | dove, secure mode on |

A bot that is targeted but not hit yet walks away: hitting first would cost it a skull. Off with Expert PvP:
sparring and `ignoreHitBack`, which do damage outside the rules. The engine asks only `botcompat::expertPvpOn()`. On a classic world a bot turns
secure mode off against a guild-war attacker (`doCombat`), who has no skull.

**Journal** (a refused attack is a `[EXPERT_PVP]` line at debug level):
```
[EXPERTPVP] hit bot= target= site=pk|gang|assist|war|vigilante|party|defence dmg= hits=
```
`hit` also comes with Expert PvP off, so both arms of a test can be compared. A raid or an
assist without `hit` is a bug.

**Test drivers** (`bot_pvptest.cpp`, pinned bots only) and the scenario run that uses them:
`pvpmark <A>;<B>`, `fleetest <A>;<B>`,
`pvparena <x,y,z>;<n>`; per bot `pvphand <hand> [open]`, `pvpskull <skull>`, `pvpstep <n|e|s|w>`,
`pvpvigilante <player>`, `pvpclear`, `pvpfrags [reset]`, `pvpwar`, `pvpparty <player>`, `pvpstate`.
the test harness runs every fight in debug mode.

### 5z. Walking through people, and waiting at crowded spots

**The rule is the server's** (`Player::walkthroughRule`, the read-only half of stock `Player::canWalkthrough`;
`Player::wouldWalkthrough` adds tile.cpp's `walkThroughPlayers` and access checks). officially: since 10.0 on Open and
Hardcore PvP (Expert PvP here) a character blocks only who its hand lets it block; players walk through each other
in protection zones and everywhere on Optional PvP. In this tree:

| world | a bot may step through | it may not |
|---|---|---|
| Expert PvP (`expertPvp = true`, the default, on `pvp` / `pvp-enforced`) | every player and bot not in a PvP situation with it (a visible GM too; ghost mode always) | a PvP opponent, a red-fist tank (contact would be an attack by the tank) |
| classic (`expertPvp = false` or another world type) | players in a PZ / no-PvP tile, at or below `protectionLevel`, anyone on Optional PvP (2nd/3rd bump within 2 s) | everyone else |
| any | same-party bots, familiars, ghost-mode creatures, NPCs on house tiles, NPCs on a PZ / no-PvP tile | monsters, other NPCs |

`walkThroughPlayers = false` blocks every player. Stock collision code is unchanged; the split only lets the bot ask.

**Who asks:** `Map::canWalkTo` (both the engine's A* kernel and the stock path search) for bots outside a PZ: a tile
holding a creature the bot may pass is floor, one it may not is a wall. Before, the planner called `canWalkthrough`
itself, whose bump counters every planned tile advanced, so a passable player was a wall to the plan and the bot's real
bumps were disturbed. The blocker probe, the detour guard and the walk-desync diagnosis skip passable
creatures too, so no bot yields to, detours round or waits for somebody it may walk through. Hibernated bots have no
body on the map, so the virtual twin needs nothing.

**Waiting** (calendar event spots, `eventCrowdStep` in `bot_event.cpp`): a bot that stands still 2.5 s on the way to
its spot probes the way. A bot in it gets the yield. Anyone else it may not pass: the bot waits on a tile beside
the way (off the creature-blind path, the most open tile within 6 steps, so it never camps a 1-wide passage a player
wants through), re-probes every 3 s, and walks on when the way clears; the job's own timer does not count the wait. A
vat tile is re-picked instead (another free tile at once). A job's waits are bounded at 5 min (own default), then the
spot is given up as `blocked`. `unreachable` / `tileUnreachable` now means no way at all.

**Pushing** (`eventCrowdPush`): somebody the server will not let the bot through can still be pushed by anyone
next to him (Push: every player is pushable, but never out of a protection zone; a monster never into one).
Before it waits, and at each re-probe of a wait, the bot rolls `botCrowdPushChancePct` (config.lua, default 70) once per
blocker per job. A miss waits as above; 0 = never push (pure). On a hit it walks up to him along the
creature-blind path (at most 4 steps, 6 s), then drags him one tile aside through `Game::playerMoveThing`, the client's
own entry. So the push lands after `pushDelay` and passes every stock check: `isPushable` (no `CannotBePushed` flag,
e.g. a GM, and not mid-step), ghost, adjacency, throw range, BLOCKPATH, nobody on the tile, the PZ / no-PvP exit,
`Player:onMoveCreature` (exercise training) and `Tile::queryAdd` (PZ-lock). The destination passes `botPushTileOk`, the
filter shared with the monster push and the Orcsoberfest orger push: no stairs, holes, teleports, fields,
step-in scripts, houses or solid items. The tile must be off the way and off the spot; the bot takes the one farthest
from the spot, then the most open. The result is read back from the map. A refusal, no tile or the cap means the bot
waits. Limits: anyone just pushed is not pushed again for 5 s (no ping-pong), a bot never pushes back whoever pushed it
in the last 10 s, at most 3 pushes per blocker per job, and the same real player at most once per 10 s and 3 times a
minute across all bots. A pushable monster stays the walk hook's an earlier change job. On Expert PvP
a skull alone never blocks (only a tank or a PvP situation does), so the pushed are red-fist players and bots and PvP
opponents. The vat re-picks a free tile instead of pushing.

**NPCs** (`botCrowdPushNpcs`, config.lua, default **false**): on, an NPC in the way gets the same roll, walk-up,
drag, tile filter and 5 s cooldown, and never counts toward the real-player cap. Off by default because on Global no
player can push an NPC (Push lists players, objects and some monsters; Infobox NPC has no pushable field),
and the stock drag refuses every NPC anyway: `Npc::isPushable()` is the NPC file's `flags.pushable` (no NPC in
the datapack sets it), and `Game::playerMoveCreature` then refuses any NPC whose `canInteract(toPos)`
holds (same floor, 4 tiles: every tile in throw range). So the option only moves an NPC on a core that lets players push
NPCs. What the bot checks: a non-pushable NPC is `notpushable` before any walk-up (no roll); an NPC somebody (a player,
another bot or the bot itself) is talking to (`Npc::isInteractingWithPlayer`, every player within 5 tiles) is never
dragged (`talking`, logged once per blocker with a `[CROWD] npc-talk` line naming the talker, the wait re-probes); a
server refusal ends the tries on that NPC for the job. The `npc=` counters of `[CROWD] 60s` count only with the option on.
Off = exactly.

**Journal:**
```
[WALKTHROUGH] bot= guid= through= kind=bot|player|npc|creature rule=expert|pz|nopvp|lowlevel|optional|party|npc|familiar at= state=   (<= 20/min)
[WALKTHROUGH] 60s steps= bots= probeSkips= total= expertPvp= <rule>=<steps>...
[CROWD] wait bot= ev= site=nest|pinata|cauldron blocker= kind= bpos= at= waitAt= open= goal= jobWaitMs=
[CROWD] wait-end bot= ev= outcome=clear|yield|timeout|push ms= jobWaitMs=
[CROWD] repick bot= ev= site=vat blocker= bpos= goal=
[CROWD] push bot= ev= site= target= kind=bot|player|npc real=0|1 ok=0|1 why=moved|refused|moved-away|gone|roll|notile|cap|notpushable|item|pushback|approach|talking roll=hit|miss|none tries= from= to= at=
[CROWD] npc-talk bot= guid= npc= talker= talkerKind=bot|player talkerAt=
[CROWD] 60s waits= clear= timeout= yield= repick= giveupUnreachable= giveupBlocked= waitMsAvg= waitMsMax= rollHit= rollMiss= pushes= pushOk= pushFail= pushNoTile= pushCapped= pushCool= pushNotPushable= pushReal= | total ... pushChancePct= | npc= npcNotPushable= npcTalking= npcPushes= npcPushOk= npcTotal= npcPushesTotal= npcPushOkTotal= pushNpcs=0|1
```
`[EVENT] cal skip ... why=blocked` is a give-up after the bounded wait. Test lane:
the test harness (a red-fist GM in the cauldron passage, then a normal player);
`bewitched_push.steps` (two red-fist players on both tiles next to the cauldron edge, back on them every 30 s).

**Depot tiles hold one person**. A tile in front of a locker lets nobody in while a player or a bot stands on it,
also where people walk through each other: tile.cpp refuses a player there, and `Player::walkthroughRule` /
`Map::canWalkTo` give a bot the same answer, so it plans to another locker (up to 5) or waits. Teleports, wakes and log-ins look
for a free tile (`isTakenSingleTile`). Acceptance, every minute: `[DEPOT_SHARE] 60s bots= shared=0`; any other number
names the bots.

### 5x. Spell coverage

`tools/spell_matrix/spell_matrix.py` regenerates `tools/spell_matrix/spell_matrix.csv`: every spell
in `data/scripts/spells` x the engine path that casts it (attack table, heal ladder, support pool,
conjure table, or the bot TU that names it) or the reason none does. `--check` fails on a castable
spell with neither (run it after every upstream sync); `--order` prints the per-vocation damage
ranking the attack selectors use.

- Attack scoring evaluates each spell's own `onGetFormulaValues` (also through a
  `return formulaFunction(...)` helper); skill spells no longer tie (exori gran ico > exori ico).
  File-level constants and `player:calculateFlatDamageHealing()` are read too, so the monk
  formulas evaluate (exori pug = 335 at level 300, skill 110, attack 50). Unreadable ones keep the
  old coefficient estimate.
- `utori *` damage-over-time spells are attack options: never on a target that already has the
  condition, only on one with HP >= the whole payload, and scored by the share that lands before
  the bot kills the target (`botDotDeliveredShare`: payload x min(1, time-to-kill / duration)).
  utori flam (1125 over 75 s) beats a level-300 sorcerer's best strike only above ~14 800 target HP.
- Divine Grenade (needTarget area) is counted around its target, not the caster.
- In-combat support spells (`tryCombatBuff`, bot_combat.cpp): Blood Rage / Protector, Sharpshooter,
  Divine Dazzle, Chivalrous Challenge, Expose Weakness / Sap Strength, Balanced Brawl, and the
  party buffs `utori/utura/utamo/utito mas sio`. Swift Foot is a fleeing paladin's haste; Nature's
  Embrace heals a party member below 40 %. Sharpshooter (heal group + paralyse 10 s) only at
  >= 90 % HP with no monster adjacent.
- Divine Empowerment (owner 2026-12-01): a party-hunt paladin standing still >= 1.5 s, in fight,
  >= 3 monsters within 5, mana after it >= 50 %, the 3x3 free of PZ / house / depot / mailbox /
  trash / bed / stairs / teleport. The bonus (+8 % damage, stage 1, while on an owned tile, 5 s)
  is the caster's only; it reaches a bot through the fork branch `divineEmpowermentStage`
  (player_wheel.cpp, FORK_DELTA). `[DIVINE_EMP] cast|check ... dmgBonus=`. #378: the cooldown is the
  server's (owner rule: engine rates), i.e. the registered 32 s minus wheel / augment / weapon-
  proficiency reductions (proficiencies.json has a -4 s perk for spell 268) -- a live 27.4 s gap is
  that, not a bug. The cast line carries `gapMs= monoGapMs= serverCdMs= baseCdMs=`; acceptance: every
  gap >= the previous cast's `serverCdMs` (100 ms dispatcher tolerance).
- Monk Inflict Wound (owner 2026-12-01): only in a slot the harmony ladder has no use for (5
  harmony with every spender cooling, or no builder castable), never when a spender/builder it
  wants comes off cooldown within the 2 s slot; landed payload must beat Double Jab's formula.
  `[MONK_STATS] wounds=`. Its payload is a fixed 750 over 30 s: landed = 750 x min(1, target HP /
  best hit x 2 s / 30 s) must beat Double Jab (335 at level 300, and it grows with level through the
  flat damage), i.e. a target above ~7x the monk's best single hit at level 300 (a boss, a training
  machine). `wounds=0` on an ordinary hunt is the rule working, not a fault (#378). Every ready,
  adjacent, PvE Inflict Wound that is not cast logs `[SPELL_SKIP] spell='utori kor' why=spender_ready|
  execute|builder_ready|slot_busy|lost_strike|dot_hp|dot_running|mana|server_refused ... landed= strike=`.
- Monk Enlighten Party (`utevo mas sio`, #375): party hunts, >= 2 members within 7, and only when
  the monk or a member in range lacks the buff (regeneration condition subid 1) or has < 20 s of
  it left; a ready cast held because the buff runs counts `[MONK_STATS] enlightenHeld=`, a cast
  `enlighten=`.
- Not cast on purpose: familiars (owner 2026-12-01: not added), avatars (#196 owner decision),
  item-consuming conjures, name-param utilities.
- **Attacks the server would refuse are not tried** (each try is a puff on the bot): for 2 s after stairs, a teleport or
  leaving a protection zone every attack, attack rune and support spell waits (`CONDITION_PACIFIED`); a chain spell needs a
  first target within its own jump, which can be shorter than its range; the spells that pull ranged monsters count only
  monsters the bot can see.
- #510 unaffordable / empty casts (bot_combat.cpp `attackSpellAffordable`, `attackRuneAffordable`,
  `noteSpellSkip`): `selectAoeSpell`, `selectAttackSpell`, the AoE/SD rune options and the party AoE
  tile scorer skip an attack the bot cannot pay for (mana within the `attackManaOk` reserve -- knights
  keep `botKnightAttackManaReservePct` -- or soul), so the next affordable option wins instead of a
  winner `castAoeSpell` refuses (`[AOE_FALLBACK] to=none`, the slot left empty every tick). Spell
  choice among affordable options is unchanged. `castAoeSpell` still refuses an area that is empty at
  the bot's real position. Telemetry: `[SPELL_SKIP] spell= reason=nomana|nosoul|noshield|notarget site=
  aoe_select|single_select|sd_select|party_aoe|castAoe ... mana= cost=` (5 s per bot+reason) and
  `[SPELL_SKIP] summary window=60s nomana= nosoul= noshield= notarget= bots=` (printed by the first skip after
  the window closes). `site=castAoe reason=nomana` should stay ~0 (a selector gap if not). The
  virtual hunt sim models no casting, so there is no twin to change.
- `[SPELL_SKIP]` (#378, `botSpellSkipDue`, bot_data.cpp): one line per (spell, why) per 60 s across
  all bots, `n=` = skipped EVALUATIONS since the last line (a bot with nothing castable re-evaluates
  every tick), detail = the latest instance. Watched: RP `exori gran con` and every `utori` attack DoT
  (why=range|resist|dot_running|dot_hp|lost_single|lost_to_aoe|lost_to_rune|lost_to_sd|mana_reserve|
  mana|pvp_mana_budget|server_refused|no_option, with `dmg=` and what beat it `beatenBy= score=`),
  `utevo grav san` (not_still|few_monsters|not_in_fight|area|mana|mana_half|
  server_refused, party context only), `exura gran sio` (level|group_cd|mana|range|sight|
  server_refused, only once a member is below 40 %), and monk `utori kor` (above). Below the spell's
  level and its own cooldown are never logged. What #378 found from the code (round-1 test):
  `exori gran con` scores 5.6 x skill + level/5 + 10 (~570 + level/5 at skill 100), so it loses to
  `exevo mas san` (500 + level/5 per monster at ML 100) as soon as two monsters stand in the caldera
  and to an AoE rune with two in its area; it wins a ranged single target every 8 s; the DoTs win only on boss-sized HP (above); Nature's Embrace
  needs an ED of level 300 and a member below 40 % while exura sio holds them above 80 %.
- `/cavebot <monk> monkdrill <1-6> [secs]` | `monkdrill stop`: training machines next to the monk for a
  rotation test. #410: on a protection-zone tile it refuses with the reason (no monster can be placed in
  PZ), and when no machine could be placed at all it says so and leaves the AI unpaused.
- `[MONK_STATS]` (#378) also carries `manaAvg= manaMin= manaLow=` (% of upkeep samples below 10 %
  mana), `starveMaxS= starveBot=` (longest run below 10 %), `potions=<id>:<n>,...` (need-potion
  drinks) and `casts=<words>:<n>,...` (every monk cast, heals included).
- Journal: `[SPELL_TABLE] voc=N` at load (every resolved spell, `f` = own formula, `c` = estimate,
  `dot`); `[SPELL_CASTS] window=600s total=N VOC:words=n ...` every 10 min (all engine casts);
  `[COMBAT_BUFF]` per buff cast on a watched bot.

### 5a. Bot guilds and alliances (#78, #79)

Bots belong to real guilds: the rows live in the stock `guilds`, `guild_ranks` and `guild_membership`
tables, so a bot's Look text ("He is Soldier of the Royal Vanguard") and the website's guild pages show
them like any player guild. **On by default** since #452 (owner decision 2026-12-03): `botGuildsEnable =
true` (`false` in `config.lua` turns it off; a full restart, like every config key). The bot account is `botHouseAccountId` (65000). Design credit: the Deletera
server (OTX 15.25 fork, research `02_OTX_FORK_DELTA.md` item 1); no code was taken from it.

**Authoring: `data/bot/authored/bot_guilds.csv`** (one row per guild; `tools/bot_csv/validate.py`
checks it; a bad file turns guilds OFF for that engine with a `[GUILD] FAILED bot_guilds.csv` line,
it does not poison the hunt data). Edit, commit, pull, `/cavebot reload` (no rebuild).

| column | meaning |
|---|---|
| `enabled` | 0/1 |
| `name` | the guild name = its identity in the DB (3-29 letters, spaces, `'`, `-`). Renaming makes a NEW guild; the old one becomes "not managed" (below) |
| `alliance` | `[a-z0-9_]` key; guilds with the same key are allies, two keyed guilds with different keys are enemies, empty = no alliance (neutral to every other guild) |
| `rank_leader`, `rank_vice`, `rank_member` | the three rank names (Canary levels 3/2/1); empty = the stock names |
| `vice_count` | how many vice-leaders (default 2, below `max_members`) |
| `max_members` | quota (owner included) |
| `towns` | `|` list of town ids (`town_mapping.csv`); empty = any town |
| `min_level`, `max_level` | level band (empty/0 = open) |
| `vocations` | `|` list of `sorcerer`, `druid`, `paladin`, `knight`, `monk`; empty = any |
| `motd`, `note` | guild message of the day (<= 255 bytes); free-text note |

**Reconciliation** (every engine load: boot and `/cavebot reload`). Rules, in `bot_guildcore.hpp`:
- Never synchronous: the engine asks the executable-side `BotGuildStore` for a snapshot, which runs on
  the bot-DB worker (own connection); the engine POLLS the result from its tick (no callback into the
  `.so`, so a reload mid-job is safe). The writes run as ONE transaction on that worker; a failing
  statement rolls the whole batch back.
- **Locks (round 11, MySQL 1213 at every boot)**: no write statement reads `players`. The bot ids come
  from the snapshot (read `WHERE account_id = <bot account>`); the statements address the guild tables
  by id. The foreign keys `guilds.ownerid` / `guild_membership.player_id` still S-lock each parent
  `players` row, so statement 1 takes exactly those rows (new owners + joining bots) in ascending id
  order in one `SELECT ... LOCK IN SHARE MODE`: `bot_market_funding.lua`'s `UPDATE players ... WHERE
  account_id = 65000` (30 s after boot) then waits for the batch instead of deadlocking with it. The
  transaction runs with `innodb_lock_wait_timeout = 10`.
- **Retry**: a batch rolled back by MySQL 1213 (deadlock) or 1205 (lock wait timeout) is re-planned from
  a fresh snapshot and re-run after 2 / 5 / 12 s (+0-1 s), at most 4 writes:
  `[GUILD] reconcile attempt=N/4 err=1213 statement=10/71 rolled back ... -> retry in 2345 ms`. Any other
  error, or the 4th failure, applies the unchanged tables and leaves `/cavebot guilds` at
  `status=failed (err=... at statement i/n after N attempt(s): <MySQL message>)`.
- A guild is **managed** when its name is in the CSV AND its owner is a bot. A CSV name that a player
  already owns is skipped whole (`[GUILD] skip ... reason=player_owned`) and never written.
- Only bot-account rows are written, and only between "no guild" and a managed guild. A bot that is a
  member of any other guild (a player guild, or a bot guild dropped from the CSV) is left there
  (`foreign=`). Every player id in a statement is a bot id from the snapshot (a bot never changes
  account); a guild is addressed by its id, or a new one by name AND the bot owner it was inserted with;
  memberships are added with `INSERT IGNORE`, so even a stale plan cannot overwrite a player's row.
- `max_members` is a cap, not a promise: with the 997-bot population the CSV quotas add up to 440 and
  the plan fills 395. Fresh Blood (levels 8-60, quota 60) has 29 eligible bots and 11 of them are
  already taken by guilds earlier in the CSV (no level floor), so 18; Dwarven Hammers (towns 7|12,
  knight|paladin, 15+, quota 30) has 34 eligible (town 12 has no bots), 7 taken by Northern Wolves, so 27.
- Members are sticky while they still match the criteria; the owner always stays (as leader).
  Free places are filled STRATIFIED: the eligible pool sorted by (town, level, id), taken at evenly
  spaced indices, so a guild spreads over its towns and levels deterministically. Guilds are filled
  in CSV order (an earlier guild gets first pick of a shared pool). A new guild's owner is the
  highest-level eligible bot that owns no guild.
- Never: delete a guild, change an owner, write a nick, touch a non-bot row. Dropping a guild from the
  CSV leaves it (and its members) in the DB as an unmanaged bot guild; delete it by hand if wanted.
- **Idempotent**: a second load with the same CSV and population plans zero statements
  (`[GUILD] reconcile ... changed=0 statements=0`); after a write the engine re-plans the written
  tables and logs `[GUILD] verify residual=0`.
- In memory: the managed Guild objects are built (ranks, motd), then ~8 bot Players per tick get
  their guild and rank (`Player::setGuild` refreshes PvP marks for every viewer, so it is paced).
  Bots loaded later read `guild_membership` through the stock loader; `registerBot` also applies the
  reconciled guild at once.

**Sides (#79)**: `botGuildRelation(a, b)` -> ally (same guild, or same alliance key) / enemy (two keyed
bot guilds, different keys) / neutral (anything else, incl. every real player in this slice). Works
by guid for hibernated bots. Used at:
- PvP, refuse an ALLY: gang victim (scout) and gang recruits (an ally of the victim), random PK
  candidates, vigilante, self-defence (a bot attacker only; a real player is always fought back),
  and `doPKAttack` (a FOCUS switch or re-engage onto an ally ends the fight, `pkExit=guild_ally`).
  Enemies stay ordinary targets wherever bot PvP is already allowed (no extra weight).
- Party, refuse an ENEMY: a party invite from an enemy-guild player is declined (`guild_enemy`); the
  autonomous party roster (live and virtual formation share `recruitPartyRoster`) passes over a
  candidate that is an enemy of the initiator or of a member already picked. Allies take the normal
  path. The virtual simulator makes no PvP decisions, so it has no other twin.

Telemetry: `[GUILD] reconcile start|plan ... attempt=|reconcile attempt=N/4 err=|reconcile guilds= created= members= changed= skipped=
foreign= statements= attempt= dbMs=|verify residual=|applied players= guilds= members= ms= status=|skip|FAILED`;
`[GUILD_SIDE] site=<gang_victim|gang_recruit|random_pk|vigilante|self_defense|pk_attack|party_invite|party_roster>
bot= other= rel= -> allow|refuse` (non-neutral only, one line per bot/other/site per 30 s).
Admin: `/cavebot guilds` (`status=done|failed (<reason>)|retrying (...)`, `attempts=`, per-guild member counts), `/cavebot guilds rel <botA>;<botB>` (names split on `;`, since bot names contain spaces).

### 5b. Guild assist (#80)

Code `bot_guild_assist.cpp`. Needs `botGuildsEnable` (bot guilds) or the #81 player-guild switch (player
guilds, #452, below); organic calls need the runtime switch
`/cavebot guilds assist on` (it starts from `botGuildAssistEnable`, default **true** since #452, at every engine
load). Design credit: the Deletera server (OTX fork `callBotGuildAllies`, research `02_OTX_FORK_DELTA.md`
item 2); no code was taken from it.

**Call.** A guild bot that takes up a fight with a player (`doSelfDefense`, decision fight OR flee; the
combat decision itself is unchanged and the outlevel-ignore branch never calls) opens a call when all of
these hold, else `[GUILD_ASSIST] skip reason=`:

| gate | reason |
|---|---|
| the bot is in a managed guild, the attacker is not its ally (`botGuildRelation`), not staff/ghost | `no_guild`, `ally_attacker`, `staff` |
| a real attacker only on a PvP world | `no_pvp` |
| a real attacker only while `botGangTargetPlayers = true` (owner rule: assist follows the gang setting) | `gang_target_players_off` |
| #123: attacker level >= `botGangMinVictimLevel` | `attacker_low_level` |
| the victim does not outlevel the attacker 2x (it handles that alone) | `victim_outlevels` |
| not in a human-led party, not standing in a PZ | `human_party`, `victim_pz` |
| one open call per attacker and per guild, `botGuildAssistMaxCalls` server-wide | `already_called`, `guild_busy`, `cap` |
| per-guild cooldown `botGuildAssistGuildCooldownMs`, roll `botGuildAssistChancePct` | `cooldown`, `chance` |
| at least one eligible ally | `no_allies` |
| #452: a player guild only while `/cavebot guilds assist players` is on (default on) | `player_guilds_off` |

**Player guilds (#452, owner decision 2026-12-03).** A real guild that took bots in (§5c) is assisted the
same way. The VICTIM may be a bot of that guild (its `doSelfDefense`, as above) or a **real member**: every
500 ms the engine looks at the online real members of the player guilds that have bots, and a member in
fight whose damage map holds a hit by a **player** in the last 2 s opens a call (`scanPlayerGuildAssist`;
re-checked per member and attacker at most every 5 s; a monster's hit never calls). The allies are that
guild's bots only (a player guild has no alliance). Every gate in the table applies unchanged: the #123
levels, the victim-outlevels rule, `botGangTargetPlayers` for a real attacker, no-PvP, staff, a guildmate
attacker (`ally_attacker`), PZ, the skull rule at engage time (a member who struck first gave HIS attacker
no skull, so the bots only watch: `hold reason=unskulled`), the density reserve, the in-view walk-in,
paced wakes, the hibernate hold and the reroll afterwards. The call line says `guild='X' kind=player_guild
victim='Y' (player)`; the 60 s summary counts `realVictims=`. Runtime sub-switch
`/cavebot guilds assist players on|off` (on at every engine load; off = no scan, and bot victims of player
guilds do not call either).

**Per-ally roll (#452).** Besides the call's own `botGuildAssistChancePct`, every eligible guildmate the
call would take rolls `botGuildAssistAllyChancePct` (default **60**) to answer at all; a no is logged
`[GUILD_ASSIST] skip ally='X' reason=roll chance=60% victim= attacker=` and counted `allyRollSkips=`. Named
allies of `assisttest` skip the roll.

**Allies** = bots in the victim's guild or alliance (same guild first, then nearest), never one that
outlevels the attacker `botGangMaxLevelRatio` x (#123), is in a party/gang/spar/trade, is pinned, on an
errand with its own run state (roam, house, shrine, fishing), PZ-locked or recently dead.
- **Awake** (IDLE, DWELLING, HUNTING patrol; same floor within `botGuildAssistRadius`): up to
  `botGuildAssistMaxAllies` join at once. A hunter keeps its hunt (exitCombat puts it back on it).
- **Hibernated** (IDLE/DWELLING twins; same floor within `botGuildAssistWakeRadius`): up to
  `botGuildAssistMaxWakes`, ONE wake per `botGuildAssistWakeSpacingMs`, through the ordinary
  proximity wake: the in-view guard stages the bot off-screen or holds it, the density cap and the z
  rule apply, `wakeproximity off` suppresses it. A held/refused wake is retried (3 attempts), then the
  next candidate. The woken bot walks to the fight; nobody pops in.
- **Density reserve** (`botGuildAssistDensityReserve`, default **true**): up to `botGuildAssistMaxWakes`
  wakes per call may pass a density ring that is full (or the outer no-wake band) and skip the 5 s
  density backoff; every other check still runs and the slot is still counted. Logged
  `wake ... density=over reserve=used N/M` (`density=ok` when the cap had room; `reserve=off` when the
  key is false, and a refused wake says `reserve=offered|spent|off`).

**Fight.** Allies walk in with `gangApproach` (never ends in a PZ). In range + line of sight they
engage ONLY an attacker with a skull (white/red/black), PZ-locked and not in a PZ: attacking a skulled
player is justified, so an ally never takes a skull or an unjustified frag. Otherwise it watches
(`hold reason=unskulled`). Engaging is the vigilante entry (COMBAT, `doCombat`; spells and runes at
engine rates; secure mode stays on, so an unmarked bystander is never hit).

**After (#452 owner rule: nobody logs out).** A hunter goes back to its own hunt (exitCombat; `done ...
-> hunt`). Every other ally, awake or woken, waits out PZ lock, in-fight and a white skull (`cooldown`; a
red/black skull cannot be waited out, it goes on once out of the fight; cap 15 min) and then **rerolls its
next activity** exactly like a party-hunt member whose party dissolves (`sendExPartyMemberHome`, #250:
IDLE where it stands, home first when it stands outside every town -- a hidden teleport, `[PARTY_HOME]
party=#0 reason=guild_assist`; the ordinary IDLE tick then picks what it does next). Logged `cooldown ...
-> reroll` and `release ... reason=fight_over|call_gone|ttl|attacker_gone|attacker_clear|approach_timeout|
cooldown_timeout -> reroll`; `rerolls=` in the summary. An ally that never got to fight rerolls when the
call ends. The off-screen walk and logout (and `botGuildAssistLogoutSpacingMs`) are gone; once released,
the ordinary hysteresis may hibernate the bot later like any other (the in-view guard applies).

**Hibernate hold.** While a bot is an ally (any phase) every other way out of the world is held, as a
trade holds a bot: the Lua hysteresis, roam, `hibernateall`, a bed, a party cascade, the population
scheduler and reclaim (`deactivateBot`). Only an operator's `/cavebot <bot> hibernate` (path `admin`)
passes. Logged `[GUILD_ASSIST] hibernate held id= ally= path=
reason=assist_ally phase= holds=` (one line per ally per 30 s; `hibHeld=` in the summary). #440: the Lua
hysteresis (which asks every 300 ms) reads `/cavebot guilds assist held` (`assistheld n= retryMs=15000 guids=`)
after a refused ask, at most once per tick and once per bot per 10 s, and does not ask a listed ally again for
`retryMs`: `[BotHibernation] assist backoff start|end guid= name= reason=released|hibernated|expired|not_listed
skipped=` (#448: an ally the assist logout hibernated ends `reason=hibernated` with its name; `not_listed` is left
for a bot gone from the list with its body still in the world), `assistBackoff= assistSkips=` on the 60-tick
`[BotHibernation]` line; `holds=` on the `path=lua` hold
line grows by about 2 per 30 s per ally (was about 100). Bounded: approach
TTL+30 s, one fight 10 min (`release reason=fight_timeout`), cooldown 15 min, 30 min in all
(`release reason=max_age`); every release ends the hold.

**Call end**: attacker gone/dead, the attacker's PZ lock over (`attacker_clear`, after a 5 s grace), or
`botGuildAssistCallTtlMs`. Allies still walking stand down and reroll (a hunter hunts on).

**Virtual twin**: none needed. Hibernated bots make no PvP decision; an ally hibernated by another path
is dropped (`drop reason=hibernated`) and its twin carries on as an IDLE bot. Perf: one hash lookup per
processed bot while any ally exists; candidate scans once per call; the engine tick part is throttled to
250 ms and idle without calls.

Telemetry `[GUILD_ASSIST]`: `call open id=#N guild= kind=bot_guild|player_guild victim= (player|bot) attacker= (player|bot) lv skull= awake= queued=`,
`skip reason=` (one per victim/reason per 30 s; a call id is taken only when the call opens, so every id
logs exactly one `open` and one `end`), `join kind=awake|woken from= dist=`,
`wake result=ok|held_inview|suppressed_wakeprox|refused landing= inview=0|1 density=ok|over reserve=used`,
`hibernate held path= phase=`, `arrive ms= joinDist=`,
`engage kind= skull=` / `engage via=self_defense`, `hold reason=unskulled|not_pz_locked|attacker_in_pz`,
`fight-over`, `done -> hunt`, `cooldown waitedMs= -> reroll`, `release reason= -> reroll|as_is`,
`skip ally= reason=roll`, `drop reason=died|hibernated|...`, `end reason=attacker_gone|attacker_clear|ttl joined=
woken= engaged=`, and a 60 s summary `[GUILD_ASSIST] 60s on= players= open= allies= opened= realVictims= ... reserveUsed= allyRollSkips= ... hibHeld= rerolls=` (only with
activity).

Admin: `/cavebot guilds assist [on|off|status|players on|players off]` (switch, keys, totals, open calls,
allies and phases).
Test hook: `/cavebot guilds assisttest <victim>;<attacker>[;<ally>...]` (`|` also separates; #452: the victim
may be a REAL player online in a player guild with bots) opens a call
as if the victim had just been attacked, skipping the switch, chance, cooldown, cap and one-per-guild
rule; every safety gate stays, including the skull rule at engage time, so attack the victim first (a
headless client, or `/cavebot <bot> pk <victim>`). Named allies are used as given (radius/floor skipped);
a named hibernated ally passes `wakeproximity off` but still goes through the in-view guard.

### 5c. Player guilds opting in to bot members (#81)

Code `bot_guild_player.cpp` (rules and SQL in `bot_guildcore.hpp`, DB side `BotGuildStore::requestPlayers`).
Independent of `botGuildsEnable`. Runtime switch `/cavebot guilds players on|off|status` (starts from
`botGuildPlayersEnable`, default **true** since #452, at every engine load). Off = no query, no write, no line;
memberships already in the DB stay (the stock login still loads them) and every relation of those bots is
neutral again.

**Invite** (the stock way: a `guild_invites` row).
- Website: the leader invites the bot by name, as for any character.
- In game: the leader or a vice-leader says **`/botguild invite <bot name>`** (player command, #452; also
  `!botguild`), or PMs the bot `ginvite` (aliases `guildinvite`, `gjoin`). The bot writes the same row the
  website would and the decision follows at once; the bot PMs the answer (accepted, or why not).
  `/botguild list` shows the bots in your guild.
- Test hook `/cavebot guilds playerinvite <guild>;<bot>` writes the row too (by guild name; never a bot-owned
  guild).

**Decision**, every `botGuildPlayersPollSec` (60 s) or right after an in-game invite: one job on the bot-DB
worker reads the invites to bots, every bot membership and the player guilds involved (plain reads, no
locks). Each invite is decided on the dispatcher:

| rule | result |
|---|---|
| the bot is in any guild (a #78 bot guild always) | decline `already_in_guild` |
| the guild has no real member | decline `no_real_members` |
| #452: the guild is at war (an active `guild_wars` row, `status` = 1, read in the same job the decision is made from) | decline `at_war` |
| bots in the guild after the join > `botGuildPlayersMaxBots` (5) | decline `too_many_bots` |
| bot level > `botGuildPlayersMaxLevelRatio` (3) x the guild's highest real member (0 = off) | decline `level_gap` |
| the same guild was declined by this bot within the hour | decline `recent_decline` |
| a bot joined this guild less than `botGuildPlayersJoinCooldownSec` (600 s) ago | **wait** `guild_cooldown` |
| roll above `botGuildPlayersAcceptPct` (85) | decline `chance` |
| the bot is not registered (not among the loaded bots), or the #78 reconcile is reading/writing | **wait** `not_registered` / `reconcile_running` |

#452 (owner, 2026-12-03) removed two rules: "never more bots than real members" (`botGuildPlayersMaxBotPct`,
deleted) and "max 2 bots of the same vocation". A guild that goes to war after a bot joined keeps it.

A wait leaves the invite in the table (like an offline character's invite); a decline deletes it (the
website shows it gone; an in-game inviter gets a PM with the reason).

**Writes** (each op ONE transaction, only the bot's own rows; the first statement takes the one FK parent
lock, the bot's `players` row, as #78's deadlock fix; a DELETE takes none):
accept = lock, delete its invite, `INSERT IGNORE` its membership at the guild's level-1 rank (the PRIMARY
KEY on `player_id` keeps any membership the bot got meanwhile; the after-read says `accept-lost`);
decline = delete its invite; leave = delete its membership row in THAT guild. Never a guild, rank, motd,
another member or another player's invite.

**Mirror.** The after-write read is the truth. `g_botPlayerGuildOfBot` (bot -> player guild) feeds the
sides: same guild = **ally** (the bot never random-PKs, gangs or vigilantes a guildmate and accepts its
party invites), neutral to everyone else. The bot's Player gets the Guild object g_game holds (built from
the read only if no member has loaded it; a Guild a bot holds is kept in g_game's map so a member's next
login reuses it) and its rank; the online list goes through `botGuildOnlineSync` (#435). A membership that
disappears (website kick, disband) takes the guild off the Player (`removed ... reason=by_guild`).

**Leave / kick.** Website kick; **`/botguild kick <bot name>`** (player command, #452) or the PM verb `gkick`
(aliases `guildkick`, `gremove`) from a leader or vice-leader of the bot's guild (the bot says a bye line
first); `/cavebot guilds playerkick <bot>`. Bots in a CSV bot guild (#78) never leave it.

**Reconcile coexistence.** A bot in a player guild is `locked` for the #78 planner (never moved, never
counted in a quota); a bot in a bot guild declines every player invite; invites wait while the reconcile
runs. Guild assist (#80) covers player guilds since #452 (§5b): an attacked bot or real member calls the
guild's bots.

**Guild channel** (`data/bot_chat/guild_talk.json`, rule based, NO LLM; owner chat filter applies). Lines
go only to that guild's channel and only while a real member has it open (`listeners=` in the log):
a join line after an accepted invite, a bye line on `gkick`, an ambient line per guild every
`ambientMinSec..ambientMaxSec` (15-40 min), a greeting (35 %) when a real member opens the channel, and
keyword replies to real members (`replies`: greet, bye, grats, hunt, help, thanks, laugh, how, loot, noob;
a bot named in the line answers at 90 %). Rate limits per guild: 20 s between bot lines, 12 lines per hour,
1.5-5 s typing delay. `offlineBotsSpeak` (default true) lets hibernated members speak too, as PM replies
already do. The tunables live in the JSON (`/cavebot reload` picks them up).

Telemetry `[GUILD_PLAYER]`: `switch on|off`, `invite bot= lvN <voc> guild= humans= bots= topLevel= war=0|1 from=website|ingame
-> accept|decline reason=` / `-> wait reason=` (once per invite and reason; #448: `guild_cooldown` carries the same
`lvN <voc>` and `humans= bots= topLevel=` fields plus `cooldownLeft=Ns`), `invite-written`, `joined bot= guild=
rank= inviter= applied=yes`, `adopted bot= guild= rank= was=<guild>|none` (#448: a membership the engine did not
write -- website accept, GM SQL -- picked up from a read; the first read after an engine load logs only
`adopted N membership(s)`), `accept-lost`, `left ... reason=kicked_ingame|admin`, `removed ... reason=by_guild`,
`FAILED op= err=`, `say bot= guild= kind= listeners= text=`, `hear player= guild= match= -> bot= in N ms | skip
reason=chance|rate`, `verb ginvite|gkick from= rank= bot= guild=`, `cmd invite|kick|list from= bot= result=ok:invite|
ok:leave|refused:<why>|busy reply=` (every `/botguild`), and a 60 s summary (only with activity).

Admin / test hooks (names split on `;` or `|`): `/cavebot guilds players [on|off|status]` (switch, rules, totals,
every player guild with its bots), `guilds playerinvite <guild>;<bot>`, `guilds playerkick <bot>`,
`guilds playerpoll`, `guilds playersay <bot>[;<kind>]` (forced line, no rate limit), `guilds playerhear
<player>;<text>` (as if the player had said it in the guild channel; no chance roll, no rate limit),
`guilds playercmd <player>;<invite|kick|list>[;<bot>]` (exactly what `/botguild` runs, as that player online).
`guilds rel <a>;<b>` shows `<guild> [player guild]` for these bots.

---

## 6. Hunting

Bots run real hunt scripts (waypoint routes + target monsters) loaded from
`data/bot/authored/hunt_scripts.csv` and `hunt_waypoints/<id>.csv`. A hunt
progresses through phases: **prepare** (depot + shops) → **travel to spawn** →
**patrol/kill** → **leave** → **resupply**, then may re-roll into another hunt.
One bot per physical spawn is enforced via a reservation system. Routes between
city POIs come from `city_routes.csv` + `city_route_waypoints/town_<id>.csv`.

> Since the BOT_CSV migration (2026-08-14) the authored data lives in git, not
> MySQL — the `bot_hunt_*` tables still exist but nothing reads them. See §6c for
> how to add a script, and §15 for what MySQL is still used for.

**Team-hunt fallback (#491).** When the reroll's HUNT bin finds no free solo spawn for a bot of
level 450+ (`HUNT_PARTY_FALLBACK_MIN_LEVEL`, every eligible script reserved), the bot tries a party
hunt through the same entry as the PARTY bin (`tryStartPartyHunt`; a hibernated bot takes the
virtual twin), with the same party cap, cooldown and strict-test-scope gates, before it takes the
fallback dwell. That is also how the party-only endgame scripts (min level 2500 = an EK-led full
party at x3 tolerance) are reached from a solo roll. Telemetry: `[HUNT_FALLBACK] bot= lvl= solo=full
(eligible= reserved=) -> party script= members= totals try= ok=`. Acceptance: the share of 900+
bots in a hunt rises from 7.5 % (#479 baseline).

**Prepare / resupply wait timer (#368).** `prepareWaitUntil` is the depot dwell (step 1) and the
shop dwell (step 3) only. The live machine clears it whenever it leaves a dwell (1 → 2, 3 → 4) and
on every move into a walk step (0 → 1 locker walk, 0 → 2), so a bot hibernated on a walk never
carries a dead timer: the virtual machine loads its next leg only with the timer at 0. A step the
virtual machine has no branch for (step 2 with a timer, step 1 without one, step 3 without one,
step 4) is mapped once onto the virtual one, `[PREP_VT] inherited ... -> clear_stale_wait |
depot_dwell | to_shop | shop_done | exit_skipped`.

**Off-floor planner wait (#310).** An off-floor waypoint gets 3 s of planner retries (cold cache).
Once one waypoint of a route used its whole 3 s from a tile without a finished plan, the next ones
from that tile (30 s) get one search: a plan that finishes in it is used as before, an aborted
search is the no-plan at once. `[WP_OFFFLOOR] ... noplan why=wait|carry|stalled|fail waitedMs=`.
A search **stalls** when it runs out of its 15 ms slice without computing a single new flood: the
whole slice went into the graph search over cached floods, so the retry after the #116 backoff
repeats it to the same depth. The planner reports that (`lastZPlanStalled_`, `[ZPLAN_BACKOFF] armed
... stalled=1`), and the wait ends there (`why=stalled`) instead of spending the rest of its 3 s on
the backoff and one more identical search. A cold-cache abort (free retry, or armed while its floods
were still growing) and a deferral still wait. The planner also remembers a stalled pair for 6 h,
keyed on the exact from tile (`ZStallEntry`): a later abort of it arms the backoff at once instead of
taking the free retry (`... stalled=1 (remembered)`); its first search always runs, and any attempt
that completes forgets it. Cost per waypoint: `aborts= slowPlans= planMs=` on the `hop` and `noplan`
lines; 60 s totals `[WP_OFFFLOOR] 60s ... aborts= slowPlans= stalled=` (slowPlans / (hop + noplan) =
slow ticks per off-floor recovery) and `[ZPLAN_STAT] ... stallMem= stallOk=` (stallOk = a remembered
pair that planned after all; must stay ~0).

**Planned hops past the FC failure guard (#420).** `startFloorChange` silently refuses once a bot has 5
consecutive FC failures, and only a reroll or an FC success clears the count, neither of which happens
inside an authored route. So a bot that failed a few stairs earlier in a hunt logged `[WP_OFFFLOOR] ...
hop <kind> at ... plan=N` for every later off-floor row, never walked one, and skipped each row 1.4 s
later as a z mismatch (2068 LEAVING wp 2-40, 2068 travel_to -> entry teleport dist 300, 1282 travel_to
wp 286-325 -> abort; 35 cases before round 9). The off-floor recovery now gives a planned hop ONE
attempt per portal per route: the count is set one short of the guard, so a failure puts it straight
back (and the planned-hop give-up blacklists the portal). `[WP_OFFFLOOR] ... hop rearm fcFails=N
portal=(...)`, and `hop refused fcFails=N portal=(...) already re-armed|fc-start` when the hop still
does not start; `[WP_OFFFLOOR] 60s ... rearm= refused=`. Acceptance: every `hop ... plan=` line is
followed by `hop ok|FAILED` or `hop refused`, and no `plan=` line is followed by a bare `Skipping
unreachable ... (z mismatch)` for the same row. Offline: `botnavsim zroute` from (33212,31208,9) to
(33183,31202,8) is the 3-hop chain the 2068 bot was refused (hole DOWN, stairs UP, ladder UP), and
(32631,31921,11) -> (32610,31902,9) the 2-hop chain 1282 needed.

**LEAVING arrival check (#420).** A LEAVING route whose cursor runs off its last row only counts as
`Returned to town` when the bot is within 30 tiles (and a floor) of that last row, or within
`HUNT_ABORT_IN_TOWN_DIST` (40, a floor) of its town's temple. A skip run that reached the last row
with the bot still in the spawn logged `Returned to town` 330-410 tiles out, and the bot then sat in
RESUPPLYING (`ROUTE_TOOFAR`) until it died. Now the reservation is released and the bot takes one
recovery route (`findNearestRecoveryRoute`); a recovery route that ends short too, or none, is the
temple teleport + RESUPPLYING the aborted-route branch uses. A last row that moves the bot (teleport,
NPC ride) is not judged. `[LEAVING_ARRIVAL] bot= script= false at= end= distEnd= distTemple=
recovery=0|1 -> route|teleport (script N)`. Acceptance: 0 `Returned to town` followed by
`ROUTE_TOOFAR` for the same bot.

**Waypoints on a teleport tile (#402).** A `node` row on a tile with a Teleport item (a magic
forcefield, a mystic flame, a portal; `TILESTATE_TELEPORT`) is stepped onto, on every route: the bot
walks to a tile next to it, then moves onto it with `FLAG_NOLIMIT`, the way the floor-change code
steps onto stairs. A `stand` row does the same in patrols and quest legs (`enableTeleportStand`); on
a hunt's travel legs a `stand` already reaches the tile through `goTo(wp, 0)`. Before #402 a `node`
on such a tile never completed. Most teleport items carry the appearance `avoid` flag
(`TILESTATE_BLOCKPATH`; magic forcefield 1949 does), and the `node` candidate loop passes over
BLOCKPATH tiles, so the bot only reached the tiles round it and skipped the row (hunt 2089 travel_to
wp 89). botnavsim walks it, because the dump has no BLOCKPATH bit. The move is synchronous, so the
row is advanced on the spot, also for a short same-floor jump that the tick's jump detector (more
than 10 tiles) does not see. `[WP_TELEPORT_STEP] bot= hunt= wp=N/M at=(tile) -> ok|fail
why=teleported|stayed|on-tile|refused|returned|bounced landed=(pos) route= type= from= ret=`, once per
step. `stayed` / `on-tile`: the bot stands on the tile and nothing moved it, which completes the row.
`returned`: a script put it back (a quest or vocation forcefield); a fail is retried every 2-3 s until
the 30 s per-waypoint timer skips the row. Authored `node` rows on teleport tiles (dump p341): 2089
travel_to wp 89, 2068/2078/2079 travel_to wp 24 and travel_from wp 21/34/21 (Farmine), 1218, 1259,
1260, 1270, 1281, 1282.

**Death mid-hunt (#384).** A dead bot is re-logged on its temple 1 s after the death (Phase 1),
chills there 10-60 s (Phase 2, state IDLE) and then resumes its saved state. The hunt it died in is
settled at the re-login, not after the chill (`resumeHuntAfterDeath`, `bot_hunt.cpp`), so the saved
state is already the new one: a #99 death loop aborts the hunt (`[DEATHLOOP] abort`, reservation
released); a death in PREPARING starts PREPARING again; a death in TRAVEL_TO, PATROLLING, LEAVING or
RESUPPLYING becomes RESUPPLYING from the temple, the ordinary post-hunt flow (depot, re-roll with
`botResupplyRehuntPct`, shops; a pinned bot keeps its script and goes back out by TRAVEL_TO). The
reservation is held until that depot re-roll, as after a walked return. A PvP death mid-hunt
(COMBAT/FLEEING) ends the fight first (`exitCombat`; a journey the fight interrupted resumes, #301).
Before #384 the bot came back in PATROLLING with its old waypoint index and walked the off-floor
recovery round the loop from the temple (Koen, hunt 11, 6+ min of `[WP_OFFFLOOR]` skips). A party
support re-joins its leader at the end of the chill as before; a dying leader dissolves its party, so
it is settled like a solo hunter. A bot that hibernates during the chill holds still in the virtual
sim until the chill ends, then resumes the saved state (`virtualDeathChillTick`; before, the sim ran
it as IDLE and could pick a new hunt on top of the old reservation).
`[DEATH_RESUME] bot= guid= hunt= phase=<before> -> abort|prepare|resupply|keep why=death_loop|
died_preparing|died_resupplying|respawned_at_temple|party town= died_at=` (live, once per death of a
hunting bot) and `[DEATH_RESUME] ... side=virtual chill_end -> <state>` (hibernated chill end).

**Stairs and the waypoint's floor.** Three rules of the walker for walk-on stairs/holes (the tile's
floor-change flags give the direction; a teleport, or a tile that goes both ways, keeps the older rules):
- *Another floor than the waypoint's:* Z-REDIRECT walks to the floor-change tile with the waypoint's x,y on
  the bot's own floor only when it leads TOWARDS the waypoint's floor (towers of consecutive stairs: Oramond
  Glooth Tower, the Edron depot-boat route). If it leads away, the off-floor recovery plans the way:
  `[Z_REDIRECT_AWAY] ... stair leads up|down -> recovery`, once per waypoint. Before, hunt 2078 (patrol wp 1 =
  a stair on z3, bot on z4) walked down to z5 and up again for the whole hunt.
- *A `node` on a stair the route takes* is stepped onto like a `stand`; the 9-tile pick took a neighbour tile
  and waited out the 30 s timeout next to the stair (also hunt 17, Svargrond).
- *A route that ends with a `node` on a stair* takes it only when the bot goes on that way
  (`WaypointFollowConfig::continuesAt`; a hunt's travel_to passes the patrol's first waypoint). Without a
  continuation it stops beside the stair. A last `stand` is stepped onto as before. Either one is done as soon
  as the bot stands on the floor it goes on (cast line `Z-REDIRECT ... already at destination`), however it
  got there; the patrol entry takes over from that spot.

An offline scan of all routes found about 900 waypoint/floor
pairs whose same-x,y stair leads away.

**PK with a hunt.** A hunting bot can be in PK_ATTACK (a gang raid member, a PK re-engage).
`exitPK` now resumes the hunt the way `exitCombat` does (state HUNTING, same phase) instead of IDLE with
the hunt and its spawn reservation still held: `[PK_EXIT] bot= guid= hunt= phase= -> HUNTING side=live`.
The virtual sim's twin (a COMBAT / PK_ATTACK / FLEEING state carried into hibernation) does the same after
the #301 journey check: `[PK_EXIT] ... from=<state> -> HUNTING side=virtual`. A bot that DIES in PK_ATTACK
with a hunt goes through `resumeHuntAfterDeath` like any hunting death (RESUPPLYING / PREPARING / death-loop
abort) instead of IDLE with the reservation left behind: `[DEATH_RESUME] ... died_in=PK_ATTACK hunt=
-> hunt decision`, then the usual `[DEATH_RESUME] ... -> resupply|prepare|abort` line.

**Walk-on floor-change arrival (#386, GRACE-FC).** A walk-on FC waypoint (stairs, ramp, open hole) is
reached when the bot leaves its floor from on/next to it. That evidence was only the lastPos/currentPos
pair, which `processBot` overwrites on every run, so it existed for ONE run and was read only inside the
500 ms z-change grace of `followWaypoints`. A run that never reached `followWaypoints` (a monster on the
landing: `doHuntPatrol` returns while `huntTargetId` is set; a corpse open, a lure pace, a straggler hold)
lost it, the grace ran out during the fight, and the bot walked back to the stairs/hole it had just used
(hunts 82 and 11). `processBot` now latches every floor change (`s_zChangeLatch`: left / landed / time);
the grace block and the normal arrival test also accept the latch when the pair says no: the bot left
wp's floor from within 1 tile of wp, is still on the landing floor within 10 tiles of the landing, and the
latch is under 60 s old. Used once (erased on arrival), replaced by the next floor change. Telemetry
`[GRACE_FC] late-arrival bot= route= wp i/n (..) left=(..) landed=(..) now=(..) age=ms in_grace=0|1 total=`.

### 6a. Lure mode — gather a pack, then kill it

A hunting bot walks its patrol **holding fire** while monsters aggro and trail
it, and only turns and fights once enough have gathered. Then the counter resets
and it goes back to luring. Without it a bot stops and kills the first monster
that comes into range, one at a time.

Pack size, first match wins (`effectiveMinMonsters`, 0 = no gathering):

0. **`min_monsters` = 1 in `hunt_scripts.csv`:** no gathering on this hunt, for every level and for
   parties: the bot attacks the first monster in range. 0 means "no number of its own" (steps 1, 3).
1. **Party hunt:** the script's `min_monsters`, else `botLurePartyDefaultMin` (3), at any level.
2. **The hunt's own `min_monsters`** in `data/bot/authored/hunt_scripts.csv` (21 dense spawns,
   3-4), when the bot's level is at least `min_level × botLureLevelFactorPct/100` (130%).
3. **Every other hunt:** `botLureDefaultMin` (2; 0 or 1 = off), from the hunt's `min_level` up.
   Until 2026-12-26 this step did not exist, so 335 of 353 hunts never gathered.

Never for quests or `traveling` scripts. A party's supports need no special handling: they
mirror the leader's attacked-creature, so while the leader holds fire, so do they.

**Holding fire also switches off keep-distance.** Retreat lives inside
`chaseTarget`, which is only reachable when the bot has a target, so a luring
mage does not kite — it walks. That is why there are nine ways out of a lure:

| # | Trigger | Meaning |
|---|---|---|
| 1 | `pack_full` | reached the pack size — the normal one |
| 2 | `hp_floor` | below `botLureHpFloorPct` — the main survival valve. With nothing in tow a weak bot just attacks what it meets |
| 3 | `timeout` | `botLureMaxMs` elapsed (`botLurePairMaxMs`, 20 s, for a pack of two); fight whatever gathered. The clock starts over only after 5 s with nothing in tow |
| 4 | `lap_wrap` | patrol wrapped past where the lure started |
| 5 | `blocked` | no movement for `botLureBlockedMs` — something is in the way |
| 6 | `support_*` / `member_hp` | aggro or damage landed on a party support |
| 7 | `shedding` | pack shrinking below its peak — we are losing them |
| 8 | `contact_stalled` | cornered while luring; fighting is how retreat comes back |
| 9 | `hunt_end_hold` | the hunt clock expired mid-lure (see below) |

The bot also **paces**: if the tail of the pack drifts past `botLurePaceDist` it
stands still to let them close — but never while something is already near, since
walking is the only spacing it has.

**Loot first.** The walk to a body is off while luring, so after a fight the bot stays put until it
has been to the bodies it wants (`corpseWalkPending`, bounded by the loot window), then lures again.
In a team of bots it waits for the walks of the whole team instead (Team hunts).

**Hunt-end hold.** A lure-armed bot is luring most of the time, so the hunt clock
usually expires mid-lure. Ending the hunt there would send the bot down its
authored return leg dragging a pack it will never target (the attack-all rule is
patrol-only). So the clock is held until the pack is down, bounded by
`botLureMaxMs`, skipped near the absolute safety ceiling.

**Overtime.** Outside a lure the hunt ends when the clock is up *and* the lap is closed. In a dense
spawn the lap never closed: fights, lures and kites held the bot at the same waypoints for up to 90 minutes.
So once the time is up there is no new lure or kite, and after 3 minutes (`HUNT_OVERTIME_FIGHT_MS`) a bot with 70 %
health or more fights only what blocks its way, like a quest; below that it defends itself. The hunt is aborted
(`reason=overtime`) when no waypoint was reached for 4 minutes (`HUNT_OVERTIME_STUCK_MS`; the longest lap has 2600
tiles, so a fixed time does not do), at the latest after 25 (`HUNT_OVERTIME_MAX_MS`). `hunt ended (... over=Ns ...)`
says how long it was over; acceptance: a few aborts at most, all of them on one script = its data. The status text says what is left: `hunting for 25m 10s, 4m 05s left`, or `time is up since 40s:
finishing the round, then home`.

Inspect with `/cavebot <bot> lure`; force it on one bot with
`/cavebot <bot> lure <n>` (`off` to clear). The heartbeat line shows
`[lure 3/5]` or `[engage 5 trig=1]`, and every engagement logs a
`LURE ENGAGE` line to the journal.

### 6b. Kite-backtrack — running the corridor instead of standing still

A keep-distance bot that runs out of room used to stand still and tank: both the
"cornered" case (no retreat path, no single step) and the 15-tile waypoint drift
cap ended in the same place. It now **retraces the patrol waypoints it already
walked** — ground it demonstrably crossed, so walkable and on the right floor —
ping-ponging over that stretch until the pack dies, then resuming the patrol at
the waypoint it is standing on.

Bounded by `botKiteDepthWps` waypoints, `botKiteMaxSpanTiles`, `botKiteMaxLegs`
reversals and `botKiteMaxMs`. The window stops at any floor change (kiting
through a ladder sheds the pack and can strand the bot), a direction is only
taken if it increases distance to the threat, and a burst that would pass through
the threat's keep-distance band is rejected.

Two behaviours are deliberately unavailable: kiting cannot start at patrol
waypoint 0 or at the lap boundary, because the already-walked stretch there
belongs to the previous lap. And while kiting, the reachability check in
`scanAndAttackMonster` is suppressed (it would run from the fleeing position) and the 10 s
health check gets twice the time — `botKiteCooldownMs`, armed only on give-up
exits, is what stops that from being re-armed forever.

A kite run belongs to the patrol it began on (#413). `beginHuntPhase` closes any run
still active when the phase leaves PATROLLING, and `endKiteBacktrack` writes its cursor
back only while the bot is still HUNTING / PATROLLING on the same script; otherwise it
keeps the current index and logs `[KITE_STALE]`. Before this, a kite that outlived the
patrol wrote its patrol index into LEAVING (`LEAVING wp 60/16`) and the return leg ended
at once on the wrong floor (hunt 23).

### 6b1. A target that runs away or hides

Many monsters run away at low health. A ranged bot kept such a target, backed off from the others, and cast nothing
for up to 10 s: every attack, area spells included, waited for sight of that one monster. The rules since (constants in
`bot_runawaycore.hpp`, engine side in `bot_runaway.cpp`; only bots that keep distance):

- **Area spells and runes** go out whether or not the bot sees its target (`castSpell`; a player target and a monk's
  target still need sight).
- **A monster that runs away is no threat:** the bot does not back off from it, and may stand next to it.
- **Finish:** the bot steps after its running target until it can hit it again. Only on patrol, not while kiting, with
  60 % health, at most one other monster too close, the target within 7 tiles and the waypoint within 12. It ends after
  4 s without hurting it, or 12 s in all.
- **Switch:** a target that has been out of sight or reach for 1.5 s is swapped for a monster the bot can hit from where it
  stands, also while kiting. "Reach" is the weapon's or vocation's, or that of a longer spell or sudden death that is
  ready. A glimpse of it (under 1 s, and not hurt) does not start the 1.5 s over. At most one switch in 3 s, unless the
  target died; the one left behind is the last choice for 5 s.
- **Health does not fall for 10 s** (20 s while kiting and for 5 s after): the target is left alone for 7 s, not for the rest of the lap. A
  monster that healed starts from its new health.

`/cavebot runaway on|off|status|reset`: off = the behaviour before, for a comparison on one server. The counters run
in both arms: `idlePct` is the share of fight time in pauses of 4 s and more without an attack spell while a monster was in
reach (3.9 % before, none since; the 4 s after the strongest area spells, which block every attack spell, do not
count), `fast`/`late` the running targets that died within 8 s or not. Log: `[RUNAWAY] 60s` (totals), `finish`, `switch`,
`idle` (one line per pause: what the bot saw at that moment). Test driver: `/cavebot <bot> testmonster <name>;<health %>;<x>,<y>,<z>`.

### 6b2. Endgame party survival

Soul War teams (2093-2096) of level 1200-1800 wiped in 1-2 minutes while the same band farmed
Gnomprona with no deaths. The journal showed that the team was never fighting together. The EK took
the area's short teleport alone. Its supports stood a few tiles away on the far side, with no path
and no sight, so `exura gran sio` was skipped for `sight` 27 times. The trail leg toward the leader
could not start, so the follow fell back to a teleport only after `botPartyTrailStuckMs` (30 s).
Six fixes, all general (no Soul War special case):

- **Blocked follower.** A support more than 3 tiles from its leader, on the same floor, with no
  walkable path that gets it at least one tile closer (goal: within min(4, dist-1) tiles) and no sight of
  it for 2 s, counts as separated. (A goal of plain "within 4" was already met by a support standing 4
  tiles away behind the wall, so it never escalated.) The trail
  walk and the separation teleport then take over. A trail leg that cannot start while blocked gives
  up at once. The leader's `[PARTYWAIT]` hold also counts it as a straggler. Journal lines:
  `[FOLLOW_BLOCKED] escalate|teleport`, and a 60 s
  `[FOLLOW_BLOCKED] marked= escalated= trailGiveUp= cleared= blockedNow=` line.
- **Short map teleports.** A teleport 2-6 tiles long (the 2093 entry, the 2095 fog portal) put its
  landing inside the follower's trail-anchor radius, so the cursor started past the jump and the
  follower never took it; with sight over the gap it was not "blocked" either. A follower within 6
  tiles of a recent JUMP's pre-tile that cannot walk to its landing now counts as separated, and its
  cursor targets that JUMP (walk to the pre-tile, wait 2 s, replay). Journal: `[FOLLOW_BLOCKED]
  jump-anchor`, and `behindJumpTicks=` on the 60 s line.
- **Entry gate.** On the last 4 travel_to waypoints (where a spawn's entry teleports sit), a party
  leader waits until every awake member is on its floor, within 5 tiles and not cut off, for up to
  90 s, then walks in. It never holds once the last travel waypoint is consumed (that is the landing). The ordinary `[PARTYWAIT]` hold allows 9 tiles and expires after 20 s, which let
  the 2095 EK take three jumps in 3 s with his team 40 tiles behind. Journal: `[PARTY_ENTRY]
  hold|release|expired`.
- **Healer sight and triage.** When the EK is under 80 %, a healer with no sight of it, or more than
  7 tiles away, walks to a tile within 4 tiles that has sight (`[HEALER_SIGHT] walk`). When the EK
  and another member inside the 3-tile mass-heal circle are both low (the other under 60 %), it casts
  `exura gran mas res` before `sio`. 60 s counters: `[HEALER_TRIAGE] sightWalk= sightNoPath= massHeal=`.
- **Hunt-aware protections.** See section 9.
- **Damaging pools.** A fighting bot (hunt target or attacked creature) cuts its walk short of a "blood of cloak of
  Terror" pool (items 33854/34006/34007). Each step on one costs 20/15/10 % of max HP as energy
  damage, and a Cloak that steps on one heals 1500-2000. Logged as `[POOL_AVOID]`, at most one line
  per 60 s. Patrol and travel walks are not cut: a pool lasts 20 min (600 + 300 + 300 s), so cutting
  them would stall a corridor.

Round 2 (the two causes left after the team fought together):

- **Overwhelm retreat.** A party leader on patrol counts the monsters (same floor, 8 tiles) attacking
  anyone in its party. At 10 or more, or at 6 or more with the team's average HP under 55 %, it stops
  fighting and walks back 5-12 tiles over ground it already crossed: its own trail (never back across
  a jump or a floor change), else the patrol waypoints behind it. The spot must lie at least 3 tiles
  farther from the pack. It fights again on arrival (or after 9 s). There is one retreat per 20 s. The
  supports follow as usual, and the chasers string out. Journal: `[PARTY_RETREAT] start|end|none`.
  There is no pull-size cap to add: lure mode already engages at the party pack size. The 2093
  swarm comes to the landing on its own.
- **2-3 tile teleports.** The trail recorder samples every 200 ms. A same-floor move of 2-3 tiles
  with no walk of at most d+3 steps between the two tiles is now recorded as a JUMP, not a STEP. The
  3-tile 2095 fog portal was sampled as a STEP, so the supports tried to walk it and stood behind the
  portal. `shortJumps=` on the 60 s `[FOLLOW_BLOCKED]` line.
- **Knight mana leech.** Knights cannot drink great or ultimate mana potions (`potions.lua`: strong
  mana is their best). Real EKs keep their mana with Void (mana leech) instead. New knights put mana
  leech on the weapon before the skill imbuements. At each hunt phase start, a knight without it gets
  it on the weapon (else the helmet), in a free sub-slot or in place of a skill imbuement. Journal:
  `[KNIGHT_LEECH]`.
- **Healer on a mana-starved EK.** Under 25 % mana the EK spends every potion turn on health. The
  healer now heals him from 95 % HP instead of 80 %, so his potion turns go to mana.
  `manaCritSio=` on the 60 s `[HEALER_TRIAGE]` line.

Round 3 (2026-12-10):
- **Behind a teleport, at any distance.** A support that stands on the near side of a same-floor
  leader JUMP (no walk to the landing) counts as separated even inside the follow distance. Before,
  two supports 3 tiles from the EK across the 4-tile 2093 entry teleport never followed. The trail
  cursor is not retired while its target is that JUMP. `behindNear=` on the 60 s `[FOLLOW_BLOCKED]` line.
- **Jumps are replayed on foot.** A JUMP node stores the tile the leader stepped ONTO
  (`departPos`): a map Teleport item next to the pre-jump tile whose destination is the landing
  (`departTp=`), else the neighbour toward a landing within 12 tiles (`departGuess=`, MoveEvent
  teleports; a guess gets one more step in the same direction). The follower walks next to it and
  steps on (`[FOLLOW_BLOCKED] jump-step`, `stepOn=`/`stepMoved=`); if the map does not carry it over,
  the old engine teleport to the landing follows after 2 s (`replayTele=`). The STEP/JUMP walk test
  now covers 2-5 tile moves; anything without a short walk is a JUMP at any length.
- **Danger gear (`[DANGER_GEAR]`).** In the Soul War hunts (2093-2096, 2103-2106, 2123, 2124; by
  identity, not a damage rule) every party bot wears a stone skin amulet (3081) or a might ring (3048)
  while the hunt is in the spawn (PATROLLING/LEAVING; members follow the leader's phase). SSA when
  physical + death are >= 60 % of the spawn's damage (HUNT_PROT profile), else the might ring. The
  items are created in place (no shopping); the stock engine eats the charges, and the 200 ms heal
  tick puts a new one on when one breaks. Outside the spawn the dwarven ring (and a monk's harmony
  amulet) come back. Journal: `equip`, `restore`, `piece`, and a 60 s line
  `equip= reequip= restore= failed= wearing= maxGapMs=` (`maxGapMs` should stay <= ~400).
- **Knight mana floor.** Under `botKnightManaFloorPct` (30) mana, a knight with HP at or above
  `botKnightManaFloorMinHpPct` (35) drinks the mana potion. Live 2093: 25 supreme health potions in
  40 s at 36-56 % HP while mana went 54 % -> 0, then no exura med ico (two thirds of his healing).
  `[BOT_POTION] why=mana_floor`. `[KNIGHT_LEECH] present` confirms the leech for party knights.
- **Healer proof.** The 60 s `[HEALER_TRIAGE]` line also counts `sioLeader=`, `sioOther=`, `masRes=`,
  `embrace=` and `missedEk=` -- healer ticks with the EK under its heal line and no heal cast for
  him, split `(sight= range= mana= self= other=)`; `cd=` (the 1 s heal cooldown) is listed apart and
  is not a miss. `missedEk` should stay ~0 while the healer has sight.
- **Gnomprona** (2092, 2118-2122) minimum level 2100 (was 2500; owner, 2026-12-10). 2099 stays disabled.

Hibernated (virtual) party hunts are unchanged: they model no damage, which is why a Soul War hunt
never dies while asleep. None of the round-2 rules has a virtual twin, for the same reason.

### 6c. Adding a hunt script

Authored bot data lives in **`data/bot/authored/`** as CSV, in git. It is not in
MySQL and not in `config.lua`, so **adding a hunt needs no rebuild and no server
restart** — commit, push, pull on the server, `/cavebot reload`.

**Tool:** `tools/cfg_importer/convert_cfg.py`, which reads OTC cavebot 1.3 hunt
`.cfg` files and writes the authored tree directly.

```bash
python tools/cfg_importer/convert_cfg.py                       # re-run the manifest
python tools/cfg_importer/convert_cfg.py --dry-run             # report + validate, write nothing
python tools/cfg_importer/convert_cfg.py path/to/NewHunt.cfg   # import one loose cfg
python tools/cfg_importer/convert_cfg.py --only Falcons.cfg    # one manifest entry
python tools/cfg_importer/convert_cfg.py --regenerate X.cfg    # lift a skip_reimport pin
```

You can also **drag a `.cfg` onto the script in Explorer**. It classifies the file,
infers name/level/town, writes the script, validates, adds a manifest row with
`enabled=1`, and copies the cfg into `tools/cfg_importer/cfg/` so the import is
reproducible from a clean clone. The console is held open so you can read the report.

**That `.cfg` directory holds three kinds of file** and the extension does not tell
them apart. Only the first is in scope here:

| kind | how to recognize it | destination |
|---|---|---|
| hunt script | has `label:travel_to` / `hunt_patrol` / `travel_from` | `hunt_scripts.csv` + `hunt_waypoints/<id>.csv` |
| city route | labels are `src-dst` pairs (`temple-depot`) | `city_routes.csv` + `city_route_waypoints/` — no cfg importer writes these; generated replacements come from `botnavsim poiroutes` + `tools/bot_route_gen/` (#140) |
| POI route | no labels at all | as above |

Importing a route cfg as a hunt would *look* fine — every waypoint lands in
`hunt_patrol` — so the importer refuses kinds 2 and 3 by name.

**The manifest** (`tools/cfg_importer/cfg_manifest.csv`) is the per-script control
file: `town_id`, `min_level`/`max_level`, `vocation_mask`, `keep_distance_*`,
`min_monsters`, `enabled`, `script_category`. **Scalar edits belong here, not in
`hunt_scripts.csv`** — a re-import rewrites that row from the manifest. The cfg's own
`label:level:` line is only a default for a *new* import; it never overrides a value
already in the manifest.

**Waypoint edits do not survive a re-import.** If a script's waypoints were hand-fixed
after import, set `skip_reimport=1` — that freezes its waypoints and targets while
still syncing its scalars. Fourteen scripts (ids 2068–2081) carry this pin today: they
were imported before `b04c1f180` added the `travel_to[0]→stand` promotion and the
teleport-gap pre-pass, so re-importing would silently change routes that work.

**Five things the importer refuses**, because `/cavebot reload` destroys the engine
*before* parsing the CSVs — a malformed tree means **no bot activates at all**, with no
previous data to fall back on:

1. a cfg that is not a hunt script (above);
2. a waypoint type outside the engine's 16-value enum (plus `npc_travel`, §6e, which the
   loader maps onto `npc_interact`), or an `npc_travel` row in `hunt_patrol`;
3. an empty `hunt_patrol` (or empty `travel_to` on a `traveling` script) — such a
   script loads clean and is then *never picked*, and `validate.py` does not catch it;
4. a duplicate `lower(name)` — the engine derives the 1-bot-per-spawn reservation key
   from the name, so two scripts sharing one would silently share a single reservation;
5. `is_quest` disagreeing with `script_category`.

For a **new** cfg two more apply, because it ships `enabled=1` and is live on the next
reload: the town must be placeable within 150 tiles of a temple/depot/boat POI
(`followWaypoints` aborts a route above 200 tiles, so a wrong town gives a script that
loads clean and fails every single run), and the cfg must state a level — without one
`min_level` would default to 1 against an uncapped ceiling, making it eligible for every
bot at every level and instantly the most-picked script on the server.

**Workflow.** The review moment is *before* push, since the script goes live on reload:

```
drop the cfg  →  read the report + git diff  →  commit + push
              →  pull on the server  →  /cavebot reload
```

Undo a local import with
`git checkout -- data/bot/authored && git clean -f data/bot/authored/hunt_waypoints`
— the checkout alone leaves a new script's untracked waypoint file behind as an orphan,
which the validator rejects.

Run `python tools/bot_csv/validate.py` after **any** hand-edit to the tree. The importer
runs it against a staged copy and publishes only on PASS, but hand-edits have no such gate.
Note that `/cavebot csv*` edits the *server's* copy in place, so a `git pull` can clobber
in-game edits.

Offline checks for a waypoint edit (WSL, `botnavsim` + a map dump): `tools/botnavsim/hunt_entryscan.sh`
(where travel_to really ends and how the patrol entry goes) and `tools/botnavsim/hunt_legsweep.sh
<botnavsim> <dump> data/bot/authored [id ...]` (#385): every same-floor leg ending on a node (`node`),
every leg with a door / use_with / machete / action / npc_interact row at either end (`act`), the walk
across a run of action rows with the rows skipped (`across`; FAIL is expected only where the action
opens the way, the dump keeps levers' stones and gates shut), and every ladder/rope/hole/stairs row
whose next row is on the same floor (`fcsame`, unwalked: a floor change the route never uses, the
shape of an imported lever or depot locker). A quest's hunt_patrol gets no wrap leg (a quest runs it
once), and a leg starting on a MoveEvent step teleport is walked from the script's destination
(`tools/botnavsim/step_tp.py`, shared with the entry scan; add a new step teleport there) (#403).

**Authoring a new sector (#490).** `botnavsim zroute ... --tiles` prints every cell a proven route stands
on (`tile x,y,z`, a hop tile then its landing), so a travel extension or a patrol leg can be sampled from a
real path instead of hand-picked. Batch 1 of #490 (ids 2099-2117) reused the travel_to / travel_from of an
existing script of the same area and placed each loop over one sector's spawns from `otservbr-monster.xml`
(spawns within 6 tiles of another script's patrol left out, so two reservations never share one spawn);
every loop leg and the wrap leg is a same-floor zroute PASS, and the entry scan walks into every new loop.
Batch 2 (ids 2118-2122) adds new travel legs through the Gnomprona ore wagons (`ore_wagons_gnoproma.lua`,
cfg `use:` on the wagon then a `goto:` to its destination, which the importer turns into use_with + teleport)
to the south and east of the z14 ground. That ground is a maze (stops 20 tiles apart can be 250 path tiles
apart), so those loops were toured on zroute path lengths, not Chebyshev distance. Batch 3 (ids 2123-2124,
min 2500): Soul War Claustrophobic Inferno past the first floor. A player gets out of each raid room only by the
zone kick when the raid ends (`setRemoveDestination(exitPosition)`, lib/quests/soul_war.lua); bots get a
bot-only passage tile per raid room instead (`moveevent-claustrophobic-inferno-raid.lua`, `[SOULWAR_BYPASS]`,
raid 1 (34000,31077,9), raid 2 (34019,31039,10), raid 3 (34027,31075,11), all in `step_tp.py`). 2123 = z9
south + z10 south, 2124 = z10 north + z11 north; the raid rooms 2/3 are left out (the kick at the raid's end
moves a bot off its loop), raid room 1 is the owner's 2093. Not routable, so left out: Ebb and Flow (bony sea devil: the floors are re-loaded every 2 min and z9 is
emptied by teleport), and the Nightmare Isles (the entry is a random mini world change loaded at startup,
not in any map dump; the existing script 2070 reaches it with a TELEPORT row from Venore). Batch 4 (ids 2125-2138):
Azzilon (Inferniarchs; Edron, through the plain map teleport at 33281,31845,8 -> 33861,32411,6, back by 33862,32413,6), one
hunt per floor (z6/z7 castle 1000, z8/z9 catacombs 1300, z10 1500, z11 2000: the Brinebrute Inferniarch, 20.3k exp / 32k hp,
is ~10 % of z8-z10 and ~30 % of z11), Barren Drift (Prospectors; Edron, the Feaster of Souls rock `use` at 33221,31703,7 ->
33876,31884,8 and back at 33876,31883,8, 900) and Marapur nagas (Darashia, `npc_travel` Chemar -> marapur, back Ziyad ->
darashia, 800). Every travel leg is sampled from a zroute between listed points (`use:` before a ladder hop); loops are toured
on zroute path lengths as in batch 2. Batch 4b (ids 2139-2155): the Dream Courts (Port Hope, 800: 4.7-6.3k exp / 5-7k hp,
the Marapur-naga band) and Rotten Blood (Darashia, 3000: 20.6-24.3k exp / 27.5-38k hp, above Soul War's 2500). The Courts
reuse hunt 15's Feyrist shrine-crossing rows verbatim (#338: Port Hope earth entrance, `use_with` small emerald 3032 on the
hub shrine, Feyrist exit shrine, hub flame `shrine_return:10`), then the courts entrance step tile 33584,32207,7 (aid 23100,
back 33672,32227,7) and the court portals (dump teleports 33695,32191,5 / 33688,32111,5, the rose bush 32016,32037,13,
32041,32022,14 -> z15); the crossing rows are hand-patched into the imported CSV, so the six court cfgs are `skip_reimport=1`.
Sectors: z13 summer (2139), east behind the rose bush (2141), z14 west next to the summer portal (2142, 8 stops). Disabled
(`enabled=0`, data kept): z13 winter (2140), z14 east (2143), z15 (2144). Every way into them crosses a Seven Keys quest door
(aid 23101, `actions_questDoors.lua`: 31983,31960,14 / 31983,32000,14 / 32051,31998,14 / 32074,31974,14 / 32091,31970,14) whose
gate-of-expertise item is in `LevelDoorTable`, so the engine's level gate (#341) reads it as level 22101 and `closing_door.lua`
kicks anyone stepping on the open door; live, a bot fails the path at 31983,32000,14 and times out (#490). Offline check:
`--wallcells` with those cells plus `--level 300`. Rotten Blood uses only importer row types: the Darashia leg (shovel holes, ropes) from zroute, `levitate_up
face_north` from 32989,32392,7 onto the Drefia tomb roof (back `levitate_down face_south` from 32989,32391,6), the roof hole
32984,32387,6, the shovel hole 32984,32390,7, the hole 32990,32388,8, the crypt entrance step 32953,32398,9 (level 250, bots
skip the KV access) -> hub 34070,31975,14 (out 34070,31974,14), then the hub's `use` portals (`actions_entrances.lua`) to each
area: Jaded Roots 14 north/south + 15 (2145-2147), Darklight Core 14 north/south + 15 (2148-2150), Putrefactory 14 east/west
+ 15 (2151-2153), Gloom Pillars 14 east/west (2154/2155; Vemiath's z15 pockets, 37 spawns, are left out). The step tiles are
in `tools/botnavsim/step_tp.py`; botnavsim does not walk the gem crossing or a levitate (those legs are live-proven only).

**Levels — how the window actually works.** `min_level`/`max_level` gate which bots may
take a script, with **0 meaning no bound**. There is no fallback: a bot with no eligible
script simply does not hunt.

For a **party**, `effectiveLevel = leaderLevel × tolerance` is compared against
`min_level` **only** — `max_level` is compared against the raw leader level. So a party
lowers the floor and never lifts the ceiling.

| leader's base vocation | tolerance | rationale |
|---|---|---|
| EK | ×3 | tank + full support, the calibrated value |
| MK | ×2 | 1.28 mitigation + harmony heals, no exeta |
| RP | ×2 | holds a front line, but no exeta and no EK HP pool |
| MS / ED | ×1.5 | no tank in the party at all |

These values hold for the leader's **full** support set (the most the election allows under that
leader: EK = every other vocation, MK = RP+ED+MS, RP = ED+MS, MS/ED = the other mage). Party size is
rolled at 2-5 (#239), so the tolerance is interpolated by the supports actually present:
`tol = 1 + (base − 1) × supports / maxSupports`. An EK duo gets ×1.5, trio ×2, quad ×2.5, five ×3
(without the monk slot: ×1.67 / ×2.33 / ×3); an ED+MS duo is already a full set and keeps ×1.5.
The `PARTY_HUNT #N formed` / `virtual-formed` lines print it as `tol=num/den`, next to the rolled
`target=` size.

**Team gate (#508).** The tolerance alone let a level-834 EK with full supports qualify for Soul
War (min 2500) with supports of any level; those parties wiped within minutes. Now, when **any**
member's own level is below the script's `min_level` (the party leans on the tolerance), the script
is admitted only if the party has at least `botPartyTeamMinMembers` members (default 4, leader
included) **and** every member is at >= `botPartyTeamMinLevelPct` % of `min_level` (default 48 since the owner's
2026-12-09 call, was 60; rounded up): 2500 -> every member 1200+, 2000 -> 960, 800 -> 384. A party whose members all meet
`min_level` is untouched (duos/trios still hunt there). The roster is recruited before the script
pick (initiator's level window ×2/3..×3/2), so the gate filters the candidate scripts for the roster
already drawn; it is the last check of the filter (`partyTeamGateAllows`, bot_party.cpp), shared by
the live (`formPartyWithLeader`) and virtual (`virtualTryStartPartyHunt`) twins, and member levels
are the live level or else `cachedLevel`. Admin-forced scripts bypass it (as they bypass the level
window). Both keys are config.lua (`/cavebot botcfg`, BOT_LEARNING table). Telemetry:
`[PARTY_GATE] reject site=live|virtual leader= lvl= members= weakest= minMembers= pct= refused=
scripts=id:min/threshold,... eligibleLeft= totalRejects=` (one line per formation that refused a
script), `[PARTY_GATE] team-ok site= leader= script= min= members= weakest= threshold=` (a party
placed on a tolerance-only script) and the 60 s `[PARTY_GATE] 60s decisions= gated= emptied=
rejects= teamOk= byScript= totals ...`. The party maps are never persisted, so a restored hunt is a solo hunt: a bot restored (restart / reactivation) on a script whose `min_level` is above its own level is dropped and repicks (`[PARTY_GATE] restore-drop bot= hunt= min= lvl=`), instead of a former party leader hunting Soul War alone. Acceptance: no `team-ok` line with `weakest` < `threshold`,
`decisions` not collapsed vs before.

**Hard gate level (#328).** The tolerance never carries a member past a gate: a hunt whose route
walks through a level door (#344) or stands on / beside a storage gate listed in
`data/bot/authored/gate_cells.csv` (x,y,z,min_level: the Goroma barrier 50, Pythius 130, the WotE
teleports 100, the snake head 40; min_level = the bot_storages.csv row that opens it) gets a hard
gate level. `levelMin` rises to it, and `partyTeamGateAllows` refuses the script when ANY member is
below it, whatever `botPartyTeamMinLevelPct` says (1218, 1248, 1273 and 319 admitted members
4 to 67 levels under their gate before). Load: `[GATE_LEVEL] hunt <id> '<name>' gate= cell=` and
`[GATE_LEVEL] cells= storage-gated hunts= levelMin raised= hunts with a hard gate=`; a refusal shows
as `id:min/gateN` in the reject line and `hardGate=` in the 60 s line. The file is optional and
hot-reloads with the authored data.

**Party roster (#239).** A formation rolls its size uniformly in [2,5] ([2,4] with
`botPartyMonkEnable=false`). The initiator keeps its own slot; the other vocations are drawn in random
order, at most one bot per base vocation, and a vocation with nobody in the initiator's level window
yields to the next unpicked one. The leader is still elected EK > MK > RP > initiator. An admin-forced
formation (`/cavebot partyhunt` with a script id) recruits every vocation. The `botPartyMaxPct` cap
is size-neutral: it admits a formation only when the largest rollable party (5, or 4 without the monk
slot) would fit, so near saturation it cannot favour duos over quads.

**`vocation_mask` gates the pick (#406).** One bit per base vocation: 1 MS, 2 ED, 4 RP, 8 EK,
16 MK. `0`, an empty cell and any mask with all four classic bits (`15`) mean every vocation,
monk included (the importers wrote 15 for "all" before the monk existed). A restrictive mask
admits a monk with bit 16 **or bit 8**: the monk is melee like the knight, so every knight-allowed
hunt is a monk hunt too (owner decision 2026-12-02). Bit **32 = strict** switches the monk-via-knight
rule off for a script whose entrance really checks the base vocation: `316` Elemental Spheres - EK is
`40` (EK + strict) because the knight soil forcefield (`movements_soil_entrance.lua`) bounces a monk.
Range 0..63 (loader and `validate.py`). All of it lives in `huntVocMaskEffective`
(`bot_engine_impl.hpp`), which the solo, party and restore checks all go through.
- **Solo picks**: live `tryStartHunt` (both passes, incl. the quest bot's hunt fallback) and the
  virtual `virtualTryStartHunt` reject a script whose mask excludes the bot (`scriptVocAllows`,
  `bot_recovery.cpp`). It runs right after the category filter, ahead of the level gates, so
  `/cavebot <bot> why hunt` counts it as `voc_mask` whatever the script's level or holder (like
  `level_low`, it is a property of the bot and is not sampled in `e.g.`). Level gates and the
  town-agnostic pick are unchanged.
- **Party picks**: live `formPartyWithLeader` and virtual `virtualTryStartPartyHunt`. The roster is
  recruited before the pick, so the leader picks only from scripts EVERY roster vocation fits
  (`scriptVocFitsParty`). An admin-forced `/cavebot partyhunt <id>` and `/cavebot <bot> hunt <id>`
  bypass it, as they bypass the other filters. `PARTYHUNT-FAIL` / `PARTYHUNT-VFAIL` lines carry
  `vocMask=` (scripts dropped by it) and `vocBits=` (the roster's bits).
- **Restored hunts** (`restoreSingleBotState`): a saved hunt the bot does not fit is dropped before
  it is reserved, as the #392 can't-hurt drop: `[VOC_MASK] restore-drop bot= hunt= mask= voc= -> repick`.
- Telemetry: `[VOC_MASK] 60s picks= excluded= virtual= partyPicks= partyExcluded= restoreDrop=
  byScript=id:n,...` every 60 s, and once per engine load `[VOC_MASK] scripts enabled= restrictive=
  notForMS= notForED= notForRP= notForEK= notForMK= mkViaEK=` (`mkViaEK` = scripts a monk gets only
  through the knight bit).
- **Mask audit (#406, 2026-12-02).** 54 masks were corrected in `hunt_scripts.csv` (none of them has
  a cfg-manifest row). Most were importer artefacts: the CloudBot README parser kept only the LAST
  vocation section that listed a folder (and filed everything under "Quests/Other" as Mage), so the
  masks now take the union of the folder's `setup_<voc>.json` files; four TibiaBot spawns kept the
  EK variant's mask after the de-dup although every vocation variant has the same waypoint list;
  ten WindBot names contradicted their mask ("for Knights" with 2, "[ANY]" with 4). Restrictive
  masks with no evidence were left for an owner call (PR #408 lists them).
- Data after the audit: 145 of 255 enabled scripts are restrictive. Pools (enabled `hunt`
  category): MS 105, ED 107, RP 117, EK 172, MK 171 of 218; 76 scripts fit a five-vocation party.

`script_type` still looks like it gates a hunt and **does not**: it is loaded and consulted by
nothing.

Be deliberate about `max_level`. Most imported scripts never had one authored — it was
derived as `min_level × 3` by the repo importers, and hardcoded to 9999 by the cfg
converter. The practical effect today is that a level-900+ bot has only **13** eligible
hunts out of 223, all of them uncapped `.cfg` imports; with one bot per spawn, at most 13
of the ~148 bots at that level can hunt at once. New scripts default to `max_level=0`
(uncapped), which is usually what you want for high-level content.

**Deleting a script** is a manual two-step: remove its row from `hunt_scripts.csv` **and**
its `hunt_waypoints/<id>.csv`. Doing one without the other is a hard validator error. The
id is retired, never reused.

### 6d. Finding bad waypoints from live play (#6)

The engine counts, per **authored** waypoint, how often live bots pass it and how often they fail
there, and ranks the waypoints by failure share. MySQL is not involved (`bot_nav_events` is off by
default and only counts per script, town and route type); nothing is persisted. Code:
`bot_wprank.cpp`; the hooks are one-line calls next to the walker's own log lines.

| counter | what it counts | where |
|---|---|---|
| `pass` | the walker reached the waypoint (incl. a teleport row, a grace floor-change arrival, Z-REDIRECT "already through", the duplicate stand after a teleport, elevator rows after a ride) | `followWaypoints` |
| `stuck` | `[WP_RECOVER]`, or the route's no-progress abort (city routes, 5 min) | `recoverUnreachableWp`, `followWaypoints` |
| `skip` | per-waypoint timeout, path-fail skip (incl. an unreachable stair), the other-component run (`[WP_ORACLE]`) | `followWaypoints` |
| `offfloor` | the z-mismatch skip, the off-floor resume and skip run (`[WP_OFFFLOOR]`) | `followWaypoints`, `recoverOffFloorWp` |
| `tp` | the hunt-entry bridge (`[HUNT_ENTRY] teleport`, charged to the LAST travel_to row), the travel_to timeout jump (the travel_to row it was on), the no-travel_to patrol jump (the patrol entry row), the `[TRAVEL_LOOP]` rescue (the head row of its last walk_to_boat route) | `bot_hunt.cpp`, `bot_travel.cpp` |
| `fc` / `door` | every FC-machine failure verdict (the 10 `s_fcConsecutiveFailures` bumps) / every door the helpers failed to open (the 7 `s_failedDoors` stamps), charged to the bot's **current cursor**: its hunt-phase row when HUNTING without a target, else its city-route row | `bot_tick.cpp`, `bot_nav.cpp` |
| `vpass` | the hibernated twin's passes (1 waypoint / 5 s; it never fails) | virtual hunt phases, `virtualTickCityRoute` |

- **Keys.** A hunt row is `(script id, phase, wp)`, `wp` 1-based among that phase's rows of
  `hunt_waypoints/<id>.csv` (the load order). A city-route row is keyed by its **position**: route lists
  are spliced and chained at load, and several paths build route lists of their own, so an index is not
  a CSV row. Its `town` is the bot's town when the slot was made. A run of skipped waypoints is charged
  to the cursor row only. Planner legs (PLEG / ZLEG) and recovery routes are generated, not authored: not
  counted.
- **Ranking.** `fail% = failures / (pass + failures)`, live counters only. A row needs at least one failure
  and 5 visits (pass + failures; not 5 *passes*, since a row that always fails has none). Ties: more
  failures first.
- **Journal.** Every 30 min (first one 30 min after the engine loads): `[WP_RANK] top=N ranked= since=Xm
  slots=used/131072 dropped= vdropped= ageouts= live pass= stuck= skip= offfloor= tp= fc= door= virtual pass= |
  win=30m pass= fails= vpass=`, then up to 10 rows `[WP_RANK] #k hunt=<id> phase=<csv phase>
  wp=<i>/<n> at=(x,y,z) type= fail=% visits= pass= stuck= skip= offfloor= tp= fc= door= vpass= name='...'`
  (or `#k route town=<t> at=(x,y,z) ...`). Counters are **cumulative** since load / `wprank reset`;
  `win=` is the last window.
- **Command.** `/cavebot wprank` = top 20 (min 5 visits); `wprank hunt <id>` / `wprank route <town>` =
  every failing row of one script / town (min 1 visit, up to 40); `wprank reset` clears the table;
  `wprank dump` writes every slot to `data/bot/dumps/wprank_<epoch>.csv` (gitignored, atomic write).
- **Offline.** `tools/botnavsim/wprank.py <journal excerpt | dump.csv>` joins each row with the authored
  CSVs (row type, label, extra_data, every route row on a route tile, a `DATA CHANGED` flag when the row
  moved) and prints e.g. `hunt 1258 'Name' hunt_patrol wp 17/120 at (x,y,z) is a ladder row that fails
  40 % (10 of 25 visits; mostly skip)`. Options `--hunt`, `--town`, `--min-visits`, `--top`, `--sort`.
- **Cost.** Nothing per tick: one hash + 1-2 probes per event (a pass is ~1 per walking awake bot per
  1-5 s, plus 1 per hibernated walker per 5 s). Fixed open-addressing table, 131072 x 40 B = 5.2 MB of
  zero static storage (#413: was 32768, which the twin filled in ~30 min), no allocation; the rollup
  scans it once per 30 min. Live events add a slot until the table is 87.5 % full, the twin's passes
  only until 62.5 % (`vdropped=` counts the rest). Once `vdropped` rises, the 60 s check **ages out**
  every slot with no live counter (virtual-only: pass 0, no failure) by rebuilding the table, at most
  once per 10 min: `[WP_RANK] ageout evicted= kept= before= cap= vdropped= ageouts= aged_total=`
  (the rollup line carries `ageouts=`). Only those rows' `vpass` context is lost; the ranking reads
  live counters only. `dropped=` > 0 means the table is full (`wprank reset`). Counters are saturating `uint16` (failures)
  and `uint32` (passes). Everything resets with the `.so` (`/cavebot reload`, restart).

### 6e. NPC rides inside hunt legs (`npc_travel`, #401)

A leg that crosses the sea or the underground rivers rides the NPC, as a player does, instead of a
`synth_bridge` teleport row:

```
travel_to,npc_travel,33176,31764,6,,npc=Captain Seahorse;say=cormaya;to=33288:31956:6
```

- **Position** = the tile the bot talks from (beside the NPC, walkable; not the NPC's spawn tile, which
  the NPC may stand on). **extra_data** = `npc=<name>;say=<destination keyword>;to=<x>:<y>:<z>` (no
  commas). `to` is where the passage lands: the next row is walked from there.
- **travel_to / travel_from only.** A ride in `hunt_patrol`, or one missing `npc`, `say` or `to`, is a
  hard load error (engine loader, `validate.py`, the importer and `/cavebot huntadd`). City routes do not
  take it (town travel has its own boat/carpet machine, `bot_travel.cpp`).
- **Storage:** the loader keeps it as `NPC_INTERACT` with extra_data `npc_travel:...` (the ABI enum is
  unchanged), so every rule for an NPC row holds: approach grace (8 s, then <= 3 tiles), lookahead
  barrier, resume never past it, level-gate mechanism, splice anchor.
- **Live** (`stepNpcRide`, `bot_waypoint.cpp`): on arrival the bot runs the town travel's dialog
  (`bot_travel.cpp` at_boat): "hi", 3-10 s, the keyword, 2-4 s, "yes", 1-2 s. "hi" is a local say; the
  keyword and "yes" go through the **NPC channel** (`botSayToNpc`, the body of the private
  `Game::playerSpeakToNpc`: TALKTYPE_PRIVATE_PN to every NPC in view), as the client sends them: the stock `NpcHandler:onSay` drops a plain say from a
  player already in interaction with the NPC. Until round 8 both town travel and rides said them as a
  plain say, so no NPC ever moved a bot (646/646 `[TRAVEL_TALK] npcMoved=0`). #420: town travel asks the
  dock's NPC for a keyword it serves (see **Town travel keywords** below). The NPC's own travel moving
  the bot (another floor or > 10 tiles from where it said "hi") is the ride; then the cursor goes to the
  next row. If the NPC did not move it (the fare, a PZ lock, a quest gate no storage grant covers, the NPC
  not within 4 tiles), the engine boards it to `to` with the travel effect at both ends, exactly as town
  travel boards after its talk, and the line says `fail`. The talk does not count against the leg's
  5-min budget (`s_huntTravelStart` / `s_leavingPhaseStart` move forward by it).
- **Landing on another floor:** when the bot lands on a floor the next row is not on (Farmine's
  steamship lands on the stage the quest reached), the cursor moves to the first of the next 12 rows on
  the landing floor that the step field reaches (`[HUNT_NPC_TRAVEL] ... resume`).
- **Skipped-ride net:** a cursor that passed a ride row without completing it (any stuck / z-mismatch /
  off-floor skip, or the jump detector advancing it a tick after a late NPC move) is caught at the top of
  the waypoint loop: a late NPC move is the ride's `ok`; a bot still on the near side is boarded
  (`fail why=skipped`). The 200-tile distance abort does not fire on the row after a ride, and the
  off-floor resume / skip-run never pass a ride row.
- **Hibernated twin** (`virtualPassNpcRides`, `bot_tick.cpp`): the twin walks the leg by index; on a ride
  row it stands at the dock, and on the step that passes it the bot is snapped to `to` (a woken bot walks
  the next row from the landing). No dialog, no fare.
- **Telemetry** (always on):
  `[HUNT_NPC_TRAVEL] bot= hunt= leg= wp= npc= dest= -> ok|fail why=no_move|npc_absent|pz_locked|skipped|bad_row
  then=board|none secs= at= npc_seen= gold= pz= total ok= fail=`, `... resume wp a -> b` / `resume none`,
  `... -> virtual at= total_virtual=`.
- **Levitate rows** (`castLevitateSpell`): extra_data `face_<dir>`, `levitate_<dir>_<up|down>` or
  `levitate_<up|down>` (no direction: the bot faces the side where the floor change lands, else north).
- **`pretend_delay` rows (#430):** the importer's mark (extra_data `pretend_delay`) for a cfg supply stop
  (bank, sell, buy_*, check_*, npc_refill). `handleActionWaypoint` stands the bot 3-10 s there, turned a
  random way, through the action-pause gate, on every route kind (travel_to, patrol, travel_from, city
  routes). The Lua follower only said a shop line there; the C++ port dropped it, so hunt 71's trainer-room
  stand (LEAVING wp 40) was left on the tick it was reached. A verbose bot logs `ACTION: pretend_delay at
  (x,y,z), standing Nms`; `[WP_PRETEND] bot= state= at= pause=ms total= avgMs=` (30 s rate limit).
- **Importer:** `npctravel:NAME,KEYWORD,X,Y,Z,AX,AY,AZ` in a `.cfg` becomes an `npc_travel` row; the row
  after it is never promoted to a teleport by the gap pre-pass.
- **Quest-gated NPCs:** bots read an unset storage as 999999 (§14), so a `>=` gate passes (Captain Haba's
  `passage` needs FishForASerpent >= 5). An exact-value check needs a `bot_storages.csv` grant: the
  steamship's Farmine landing (`TheNewFrontier.Mission05[1] == 2` = stage 3, z10) is granted from level 15
  for hunt 31. A script that needs an item gets an `isBotPlayer()` bypass in that script (+ its FORK_DELTA
  row). The sea serpent "portals" (31938,31041,6 / 31939,31050,6) are not one: their MoveEvent sits on
  FC_DOWN stairs, so it never fires; hunt 62 keeps a `synth_bridge` beside each.
- **Offline:** `botnavsim` has no NPCs: check the walked legs either side of a ride (`walk` / `zroute` from
  the row before to the ride row, and from `to` to the row after). `hunt_entryscan.py` takes a travel_to
  that ends on a ride as ending at `to`.

Hunts using it: **31** (Edron boat to Cormaya, the steamship Cormaya <-> Farmine both ways, the boat
Cormaya -> Edron back), **62** (Captain Haba Svargrond <-> the open sea), **1500** (Old Adall and Lorek from Port Hope to the Darama pass, The Blind Prophet
into the Forbidden Lands).

**One travel_to = one way.** Hunts 1500 and 1221 had two ways one after the other in their travel_to, so the bot
walked almost to the end, jumped back to town and walked again.

**Town travel keywords (#420).** Town travel used to ask the captain for the destination town's NAME,
which most captains do not serve (round 9: 28 of 33 `npcMoved=0`; Rathleton is `oramond` to every
captain, Captain Harava in Issavi sails only to Darashia, Venore, Oramond and Krailos), so the board
carried nearly every trip. `data/bot/authored/npc_travel_keywords.csv` (npc, keyword, dest_x/y/z)
lists what each NPC serves; it is GENERATED from the NPC scripts by
`tools/travel_keywords/extract_npc_travel.py` (re-run after an NPC script changes; 67 NPCs, 245
keywords; a keyword whose destination is computed in Lua is not listed). A keyword serves a town when
its destination is within 12 tiles of one of the town's travel positions, else when that is the
nearest town to it. `startTravel` prefers a dock (boat / carpet) whose NPC serves the destination
(`[TRAVEL_DOCK] bot= town A -> B dock (old) poi -> (new) poi npc= say=` when it switches), and the
dialogue says the served keyword. No serving NPC: the town name and the board, as before (no multi-hop
yet). `[TRAVEL_TALK] <bot> hi/destination/yes town <from> -> <to> npc='' say='' served=0|1|-1 npcMoved=0|1
(N tiles from the dock) servedTotal= unservedTotal=`; `from` is the town the talk started in (it printed
`D -> D` on moved trips). Acceptance: `served=1` lines mostly `npcMoved=1`; `served=1 npcMoved=0` is the
regression to look at (fare, PZ, a quest gate). A file missing at load is a warning, not a load failure.

---

## 7. Chat

Bots talk using a large template corpus (`data/bot_chat/phrases.json`).

- **Banter** (local say) is **observer-gated**: it only fires when a real player
  or cast viewer is within view, and is throttled per nearby player so bots don't
  spam. `botChatCooldown*`, `botChatMasterChancePct`.
- **Advertising** runs on the trade channel (`botAdvertisingInterval*`).
- **Keyword replies** — a nearby bot answers when a player says or PMs a
  recognized phrase (price/trade/greeting), after a short "typing" delay; PMs work
  even for hibernated bots. Said out loud: the nearest eligible awake bot within
  earshot (|dx|<=8, |dy|<=6, same floor), a standing (IDLE/DWELLING) bot first, else a WALKING traveller
  (walk_to_boat / walk_from_boat / arrived, not mid floor-change) which answers from
  the quick end of the delay; a reply whose speaker left the player's screen is
  dropped. Every decision logs `[CHAT_REPLY] queued|said|skipped|dropped|none`
  (always on; #122). `botHibernatedChatEnabled` gates channel chat for hibernated bots.
- **Anti-repeat / throttle** is entirely in-memory (`botChatAntiRepeatRingSize` +
  time-windowed cross-bot dedup) — no two bots repeat the same line in a window.
- `botChatVerboseLog` logs each emission to the journal (debugging).
- **Human chat corpus (#416, `botChatCorpus`, default ON)** — `data/bot/authored/chat_lines.csv`
  (~94k lines real players said in recordings, by class other/laugh/question/greet/bye/trade/art/spam,
  language and situation; names are `%name`, no contacts, no slurs or hate speech),
  `chat_pairs.csv` (which line answered which), `chat_langs.csv` (speaker shares). With
  it on, the ambient local-chat slot (`tickLivenessBehaviors`) says a corpus line instead of a
  phrases.json idle/banter line, under the same gates (master / idle-bucket chance, chattiness
  cooldown, observer on screen, per-player throttle). A line may be followed by the same bot's
  burst line (`botChatBurstPct` 50), answered by a nearby bot from the mined pairs
  (`botChatReplyPct` 45, x`botChatReplyDecayPct` 65 per exchange, at most `botChatReplyMaxDepth` 4),
  and a real player's line no keyword reply took gets a corpus answer at `botChatReplyPlayerPct` 10.
  Lines are filtered by the bot's situation (depot/temple/town/hunt/party/pvp; `npc` lines are never
  said). Each bot has one stable language; `botChatLanguages` (default `en`) lists the languages
  spoken as such, every other bot says the English rendering. Local say only, never World Chat;
  keyword replies (phrases.json) work as before. Off = phrases.json path, unchanged. Journal:
  `[CHAT_CORPUS] loaded N lines ...`, `[CHAT_SIT] corpus: ...`, `[CHAT_CORPUS] 10min said= total= ...`,
  per line `[CHAT_CORPUS] say bot= ...` for cast-watched / verbose bots (`botChatCorpusLogAll`: all).
- **ASCII art figures (#23)** — the `art` class of the human chat corpus
  (`data/bot/authored/chat_lines.csv`, mined from real players; said ambiently by the
  corpus local-chat slot below, at the class's corpus weight, so rarely). Client limits
  (OTClient Redemption 4.2): a bubble line wraps at **275 px** (`StaticText::compose`,
  `wrapText(275)`) in `verdana-11px-rounded` (4-10 px a glyph), so art wider than
  `asciiMaxPx` is dropped at load (37 of 181 rows). A real player can't type a newline and
  the server drops a typed say over 255 chars, so every mined figure is ONE say; there is
  no multi-say figure and no pacing. On top of the corpus gates: one figure per real
  observer per 15-30 min (`asciiObserverCooldownMinMs/MaxMs`), the same figure never twice
  by any bot within `asciiDedupWindowMs`. Reactive figures: a bot that answered a greeting /
  thanks out loud follows with a friendly or face figure (`asciiGreetPct` 8, `asciiThanksPct`
  12); an insult said near bots ("noob", "stfu", ...) draws a rude figure (`,,|,,` and kin)
  from the nearest bot that could answer (`asciiInsultPct` 25), after `asciiDelayMin/MaxMs`.
  Tunables live in `phrases.json _meta.config` (hot-reloadable). Journal:
  `[CHAT_ASCII] loaded art= dropped_wide= ...` per load, `[CHAT_ASCII] bot= fig= lines=1 to=
  why=ambient|corpus-reply|greet|thanks|insult ...` per figure, `[CHAT_ASCII] refused ... reason=`
  (1/s) for a reactive figure that did not fire. Offline check:
  `python tools/bot_chat_generator/check_ascii_art.py [--list]` (width, mood tags, banned words).
  Hibernated bots say nothing locally, so there is no hibernated twin.

---

## 8. Market

Bots keep the player market lively from the `bot_market_*` data (priced from
gold-NPC shop items, currency-aware):

- They **create auctions and bids**, **cancel** stale ones, and **accept**
  matching offers, at realistic prices.
- Funded from a bot bank pool so offers are real and fillable by players.
- **New dates at the start.** Bots renew offers only while the server runs. At every start, before the
  core's expiry check, bot offers older than the 7-day purge age get dates spread over the last 6 days
  (one UPDATE). A server that was off for months, or a database seed with old offers, starts with a full
  market, and the core does not give 20,000 expired offers back one by one. `[MARKET_DATES] renewed= ms=`.
- **Market fill (AHBot-style floor).** A fresh DB (local/portable launcher, new test server)
  does not start empty: at boot (+90 s) and every 30 min `BotMarketFill`
  (`globalevents/bot_market.lua`) counts the bots' live offers (younger than the 7-day purge age).
  Below 60% of the target (`FILL_TARGET` 20000, capped at 90% of bots x
  `maxMarketOffersAtATimePerPlayer`), it lists up to 150 offers/s (~2.5 min for 20k) through the seller pass's own picker,
  prices and depth caps, spread round-robin over the active bots, until the target is reached. It
  waits for each batch to be stored and sizes the next one to ~0.5 s of database time, so on a slow
  database the fill takes longer instead of holding up the bots' other saves.
  Tunables: `BotMarket.FILL_*` in `lib/bot_market_data.lua` (Lua only, no rebuild, next restart;
  `FILL_TARGET = 0` turns it off). Telemetry: `[MARKET_FILL] check ... -> skip` on a filled
  market; `start` / `progress` / `done reason=target|saturated|bots_full|db_error|no_answer`
  with `waitMsMax` (healthy < 2000).

### 8a. Trade window with players

A real player can **buy from and sell to an awake bot through the normal trade window**
(right-click the bot -> Trade with ...). Code: `src/creatures/players/bot/bot_trade.cpp`.

- **What the player offers decides the deal.** Coins (a stack, or a bag holding only coins)
  = you are buying: the bot counter-offers the dearest stack in its backpack that your coins
  cover. Items without coins = you are selling: the bot counter-offers one coin stack (gold,
  platinum or crystal, rounded down to fit in 100 coins). Coins and items together, store
  items or an item the bot has no price for are refused with a line ("I don't need X.").
- **Stock is real and finite.** A bot sells only what is physically in its backpack (worn
  equipment never); there is no depot or virtual stock. It pays from its own bank balance:
  the coin stack is created only after the same value left the bank, and goes back to the
  bank if the trade does not complete. Coins it receives go into its bank (the coin objects
  that arrived in the transfer, capped at the bot's measured coin gain).
- **Room first.** The bot asks the stock transfer's own dry run (`internalAddItem(..., test)`,
  capacity + a free slot) before it counters, again after minting its payment, and for both
  sides right before it accepts: "I can't carry that." (`why=bot_no_cap|bot_no_room`, a
  refusal when it is already true at the request) / "You can't carry that."
  (`why=partner_no_cap|partner_no_room`).
- **Success is judged by outcome, not object identity.** Stock `internalMoveItem` moves a
  whole stackable (coins, runes, potions) by cloning it and removing the original, so the
  offered objects are gone even when the trade worked. The bot snapshots both sides before
  `playerAcceptTrade` (coin value + per-id counts of each offer) and calls it done only when
  the coins moved exactly and each side's own offer left it. Gold budgets and `gold_in`/
  `gold_out` are charged by the coins that actually moved, whatever the verdict.
- **Stock handlers only.** The bot uses `Game::playerRequestTrade` (its counter-offer),
  `Game::playerAcceptTrade` and `Game::internalCloseTrade`, exactly like a client. It has no
  client: the send functions are `if (client)`-guarded, and the engine polls the bot's own
  `tradeState` every 200 ms (aiPaused/pinned bots included).
- **The bot accepts last, after a re-verify.** It never holds a standing accept: once you
  press Accept it waits 0.4-1.2 s, re-reads your offer (identity + every item inside +
  value), and only then calls `playerAcceptTrade`, which runs the transfer in the same
  call. Any change to your offer after the bot named its price closes the trade ("You changed
  the offer. Declined!"); stock `Player::checkTradeState` closes it too.
- **Prices (#70).** Reference = `bot_market_item_prices` (market_max -> npc_sell -> npc_buy,
  the market's own order), else the item's NPC prices. **A stackable that a gold NPC shop sells
  is capped at the shop price** (round 13: the scraped market_max made a worm 1600 -> a 2944gp
  quote; the shop price is `ItemType::buyPrice` from the NPC Lua, because the table's npc_sell
  column also holds loot buy-back values). Non-stackables keep the market reference;
  `[BOT_TRADE] prices loaded ... shop_capped=N`. Each bot has a fixed personality from
  its guid: it **buys at 50-120 %** and **sells at 80-250 %** of the reference. A repeat
  customer earns **credit** with that bot (2 % per completed trade + 1 % per 100k traded,
  max 10 %, in memory, forgotten after 7 idle days or a reload): cheaper sells, dearer buys.
  Every quote is then clamped to one **no-arbitrage band shared by all bots**: a bot never
  pays more than `min(90, botMarketBuyFloorPct-5)` % of the reference or 90 % of the NPC shop
  price, and never sells below `max(115, botMarketSellCeilingPct+5)` % of the reference or
  110 % of the NPC buy-back price. So buy-from-bot-A / sell-to-bot-B, NPC <-> bot and trade
  -> market-accept loops all lose money. `/cavebot trade table <ids> [bots]` prints the
  per-bot quotes.
- **Safety.** Refused (and an open trade closed) while the bot is in combat, fleeing, PK-ing,
  targeting a monster, PZ-locked or takes damage; a trade holds the bot still (no walk, no
  reroll). Per player: one request per 5 s, 40 per hour, 5kk of goods sold to bots per 24 h;
  per bot: 2kk paid out per 24 h; 15 s cooldown for the same bot + player after a cancel;
  one window is at most 1kk (100 crystal coins); a session times out after 90 s.
- **Hibernated bots cannot trade** — they are not in the world, so the stock request answers
  "Sorry, not possible." A bot in a trade refuses ambient hibernation; an explicit one
  (admin/bed/hibernateall) or a deactivation closes the trade and refunds minted coins first.
  A `/cavebot reload` forgets open sessions: a window the new engine never opened is closed
  (`why=orphan`) and never accepted.
- **Telemetry** (always on): one line per session end
  `[BOT_TRADE] bot='..' player='..' mode=sell|buy|- gave='..' got='..' value=<gp> price_pct=<% of ref> credit=<%> -> done|cancel why=<reason>`;
  a session that reached the transfer appends `coins_in=<gp> coins_out=<gp> banked=<gp> bank=<balance>`
  (and `check='<first failed condition>'` unless done). **Overpayment gets change** (round 13): a
  sale paid with more coins than the price moves the difference from the bot's bank to the
  player's bank after the transfer ("Your change, 9997gp, is in your bank."), logged as
  ` change=<gp> to='bank' player_bank=<balance>`; counter `change=<gp>/<trades>` in `trade status`. `why=transfer_failed` = nothing moved
  (minted coins refunded); `why=transfer_partial` = something moved but not all of it (also an
  error line `[BOT_TRADE] partial transfer ...`; should never appear), plus `[BOT_TRADE] prices loaded refs=N ...` at every engine load. Counters:
  `/cavebot trade status`. Kill switch: `/cavebot trade off` (runtime, resets to on at load).

### 8b. Chat negotiation in an open trade (#71)

While a player has a trade window open with a bot, that bot reads the player's **local chat and
PMs to it** (rule based, no LLM; words, item aliases and reply lines in
`data/bot_chat/trade_talk.json`, reloaded with the engine).

- **What it understands:** an item (items.xml names, plurals, aliases like `gmp`, `sd`, `uh`),
  a count (`2`, `2x`, `x2`, `two`; `5k`/`200gp` are prices, never counts). **A number without an
  item is an order only alone (`5`) or with a count word** (`give me 5`, `5 more`, `I'll take 3`,
  `how much for 5`; `words.count_words`). A line with a chatter phrase (`I'm level 50`, `lvl 50`,
  `I have 100 hp`; `words.chatter`) is never an order unless it also has a count word, and a
  number right after `level`/`lvl`/`ml` is never a count. Contractions are one word (`I'm` ->
  `im`). `all` (the bot's biggest stack, max 100, one item if not
  stackable), `how much`/`price`, `what do you have` (up to 5 items with unit prices), `yes`,
  `no`, `cancel`/`nvm`/`bye`. Anything else is small talk and goes to the ordinary reply layer.
- **A request changes the deal.** "2 great health potion" -> "Ok, 2 great health potions for
  Xgp. Put up the coins." Stock trade has no "replace my offer", so the bot **closes the window
  and re-opens it as the initiator** with exactly that stack (split off a bigger stack if needed:
  the count is removed first and added back as a new stack, so nothing is created or lost). The
  player gets "<bot> wants to trade with you", offers coins, the bot checks them, says "Accept
  when ready", and from there it is the slice-1 OFFERED re-verify with the bot accepting last.
- **Quotes need a yes.** A price question ("how much for all?") or a request the bot cannot fill
  exactly ("I only have 37", "one at a time") is a quote; `yes` within 30 s makes it the deal,
  `no` drops it.
- **Coins that cover nothing** no longer end the session: the window shuts with "Not enough.
  1 great mana potion is Xgp. Tell me what you want." and the bot waits 25 s for an answer.
- **Wrong payment = strike.** If the coins the player puts up after a re-offer do not cover the
  agreed price (or are items), the bot says "Needed X, you offered Y. Try again.", closes and
  re-offers. The **third** wrong offer calls the player a scammer out loud, warns the Advertising
  channel ("Beware of <name>, tried to scam me."; `botTradeScamCall`, `/cavebot trade scamcall
  off`). #450: there is **no ban** any more -- the warning line is the only consequence (the
  journal logs `ban=none`); the 24 h refusal and its `scammers`/`forgive` commands are gone.
  #460: the warning is posted with `ChatChannel::talk` directly, not `Chat::talkToChannel`: that
  path failed for most bots (`adv=0`) because only the chattiest ~25 % join Advertising at
  registration (`ChatChannel::talk` refuses a non-member) and `advertising.lua` mutes a second line
  within 120 s (and free accounts under level 20). A non-member joins for that one line and leaves
  again; the warning is not an offer, so the 120 s offer mute does not apply.
- **Same safety as slice 1:** combat/PZ/damage refusals, budgets, credit, cooldowns and the
  per-player request rate all still apply; a negotiated session is capped at 5 minutes overall.
- **Telemetry:** `[BOT_TRADE] talk bot= player= pm= phase= heard='..' item= count= all= -> <act>`
  (act = reoffer|quote|only_have|one_at_a_time|dont_have|not_sold|same|want|price|stock|yes|no|
  hint|cancel), `[BOT_TRADE] reoffer ... -> offered|failed why=`, `[BOT_TRADE] payment ...
  needed= offered= -> ok|wrong strike=N/3`, `[BOT_TRADE] scammer ... adv=0|1 via=member|joined|-
  muted=0|1 [why=scamcall_off|no_line|no_channel|join_failed|talk_failed]` (`muted=1`: the bot had
  the 120 s offer mute, which no longer matters). The session end
  line gains ` talk=N reoffers=N strikes=N routed=0|1`. New `why=`: `player_cancel`, `player_no`,
  `declined` (the player closed a re-offered window), `no_payment` (60 s), `scammer`,
  `talk_timeout`, `reoffer_stuck`, `partner_busy`, `split_no_room`, `split_failed`.
  Chatter that names a number or item logs `[BOT_TRADE] talk ... count= number= -> chatter (not an
  order)`; `number=` is the first number even when it is no count (#441: "I'm level 50" -> count=0
  number=50, which used to log nothing).
- **Wording:** plurals come from items.xml `plural`, else a name without article that ends in
  "s" stays as is ("brass legs"), "pair of X" -> "pairs of X", else English endings; `%them` in a
  line agrees with `%count` ("Want it?" / "Want them?").
- **Regression table:** `/cavebot trade parsecheck` runs the round-13 chat lines and wordings
  (journal `[BOT_TRADE] parsecheck ... PASS|FAIL`, reply `pass=N/M`).
- Switch: `botTradeChat` (config.lua) / `/cavebot trade chat on|off`.

### 8c. wts/wtb router (#72, reworked by #450)

A player who posts **"wtb great mana potion"**, "buying 100 sd", "wts boh" in the **Advertising
channel** (ch 5) gets **one** PM from **one** bot that can serve it. #450: local say, World Chat
and the Rookgaard channel are no longer heard (a local line is only open-trade talk, §8b), and
there are no minimap marks and no "say it out loud" answers.

- **What:** only items in `phrases.json` `trade_items` (the advertising catalog; intent 0 = both
  sides, 1 = bots sell (a wtb), 2 = bots buy (a wts)). Anything else -> `none why=not_catalog`,
  the wrong side -> `why=catalog_side`.
- **Catalog ids (#461):** items.xml gives several ids one name (stealth ring 3049 in the bag / 3086
  worn, soft boots 6529 / 3549, time ring, death ring, firewalker boots, wolf tooth chain, dragon
  claw, the noxious spawn claw), and the generic name lookup returns any of them. A catalog name
  is resolved once per engine load to ITS id: among every items.xml id with that name, one with a
  trade reference (`bot_market_item_prices` / NPC price), not the worn/active form
  (`transformDeEquipTo`), not decaying, reference closest to the catalog's `price_min..price_max`,
  then the lowest id. Player-typed names and the catalog's aliases look in that table **first**,
  the generic lookup only for non-catalog names, so a wtb routes, quotes and mints the bag id.
  Load-time check: `[BOT_TRADE] catalog id-mismatch name='..' generic=<id> (ref= worn=) catalog=<id>
  (ref= worn=) ids=N -> using <id>` per name the generic lookup would map elsewhere; the summary line
  is `[BOT_TRADE] catalog items= unresolved= id_fixed= names_mapped=`.
- **Who answers:** the nearest **sleeping** (hibernated) bot that is IDLE or DWELLING, not pinned,
  not on a trip/errand, not trading, not holding a deal for someone else, and under the pair limit
  (§8d). Awake bots are never recruited, so no errand is torn down. Its price comes from the slice-1
  quote personality (unit price, credit, 2kk/day budget and bank for a wts).
- **How:** after a 1.5-4 s "typing" delay a PM with the quote ("37 great mana potions for 7770
  (210 each). Deal? I'll bring them to you."). No count in the post -> it asks "How many?" first.
  Lines: `router_sell`, `router_buy`, `router_ask_count(_buy)`, `router_where` in `trade_talk.json`.
- **The deal:** the quote is held for `botTradeRouterHoldSec` (180 s). PM replies to that bot:
  `yes` -> the bot comes to you (§8d); a number re-quotes; "where are you" -> "I'll come to you";
  "nvm"/`no` releases it. One deal per player at a time; a delivery bot that is only walking away
  (LEAVING) no longer counts (#459: `in_delivery` / `player_has_delivery` only while it approaches
  or trades).
- **No spam:** only the poster gets a PM; one answer per (player, mode, item) per
  `botTradeRouterCooldownSec` (60 s), one per player per 10 s, max 20 per player per hour.
- **Hook:** a `game.cpp` `playerSay` hook calls `/cavebot _global trade hear <ch> #<id>;<text>`
  (FORK_DELTA row); only ch 5 is routed. Test without a client:
  `/cavebot trade hear 5 <player name>;wtb great mana potion`; parser check: `/cavebot trade parse <text>`.
- **Telemetry:** `[TRADE_ROUTER] player= chan= mode=wtb|wts item= count= heard= -> pm bot= dist=
  town= unit= quote=` / `-> none why=no_item|not_catalog|catalog_side|unpriced|in_trade|
  in_delivery|cooldown|rate|rate_hour|no_bot|no_buyer|player_budget|too_rich|pair_limit|...`
  (max 1 per second), `[TRADE_ROUTER] sent bot= player= via=pm`, `[TRADE_ROUTER] hold-end ...
  why=traded|expired`, `[TRADE_ROUTER] pm-reply ... -> yes|quote|ask_count|where|cancel`.
  Counters on `/cavebot trade status` (`router=adv:1 heard pm none deals pending`).
- Switch: `botTradeRouter` / `/cavebot trade router on|off`.

### 8d. The bot comes to you (#450)

A `yes` to the router PM (or the `deliver` test hook) sends the bot to the player:

1. **Wake off-screen.** The bot is force-woken on a staging tile near the player that no real
   player or cast viewer can see (the §4a in-view guard; `inview=0` in the start line). No such
   tile, or the landing came out on screen -> it goes back to sleep (`refused why=landing_off|...`,
   PM `delivery_fail`).
2. **APPROACH** (`goToWithDoors`, re-planned every 2 s, at most 120 s -> `unreachable`): it walks as
   close as it can (trade range 2 with sight line). A PM `nvm` cancels on the way.
   #473: the FC machine does not run while a delivery holds the AI, so a floor-change state is reset
   on the wake (a stale one carried over the hibernation: round 18 Akida `fc=4`) and on every
   approach / leave tick it shows up (`fc_reset where=wake|awake|approach|leaving`); after 3 resets
   with no step for 10 s the approach ends early (`outcome=fc_stuck`, not the 120 s `unreachable`).
   #473: a sleeping bot holding a router quote is refused the plain proximity wake for the quote hold
   (180 s; `hold_wake`, once per hold), and a bot that is awake anyway at the `yes` (a cast / named /
   party wake) is accepted when it is idle in town: on nobody's screen it is hibernated again and takes
   the normal off-screen wake (`awake_accept ... -> unseen: rehibernated`, start `via=rewake`; the
   landing is flooded out of the player's tile, so its walk-in is known to work); on someone's screen
   within 40 tiles on the player's floor it walks over from where it stands, no wake step (`-> walks
   over`, start `awake=1`); on someone's screen and farther the deal fails (`awake_far`).
   The router still quotes sleeping bots only, by virtual position (it may be in another town).
3. **Mint + open.** On arrival it creates a **temporary** bundle of the agreed amount: one item /
   stack, or a **bag** (up to 8 pieces) / **brown backpack** (up to 20) when it needs more than one
   slot; for a wts, the agreed coins taken from its bank. Seeded slots are freed if needed and a
   temporary capacity boost covers the weight. It opens the trade itself (`delivery_open_sell|buy`)
   and waits for the player's offer.
4. **Judge + accept.** The offer is checked like slices 1/2 (outcome-judged transfer, coins inside
   containers count, change for an overpayment); for a wts it must be exactly the agreed items and
   nothing else (`delivery_wrong_items`). A wrong offer is a strike: two retries, the third calls the
   player a scammer in Advertising (`scammer_adv`, no ban) and the bot leaves.
5. **LEAVING.** It thanks the player (or not), walks off-screen, is teleported home and hibernates
   (`hibernateBot` path `trade_delivery`). A non-completed outcome destroys the minted bundle /
   refunds the coins; the cap boost is always removed. The delivery holds both the AI and the
   virtual twin (`tradeHoldsBot`), so neither moves the bot meanwhile.
   #459: "gone" = off EVERY observer's screen (real players + cast-watched bots, the §4a anchor
   set, `WAKE_VISIBLE_MARGIN` wide), never "near the leave tile".
   #463: the leave walk is a path the engine plans itself, every step checked with the server's
   own walk test for the bot (`Map::canWalkTo`: walls, immovable blockers such as the Thais temple
   coal basins, houses, creatures outside a PZ) and never onto a floor change, a teleport, a height
   step, a step-in MoveEvent cell or a magic field. In order: (1) **`retrace`** -- the approach as it
   was walked (recorded from the off-screen landing, one floor, adjacent steps; a floor change or a
   walk-in over 160 steps gives it up; #473: a fast bot's move of several tiles between two ticks is
   bridged along the walk it was given, else by a straight line of safe steps up to 10 tiles,
   `trail-break why=z|gap|long` when not) walked backwards to the first tile off screen; (2) **`walk`**
   -- a BFS out of the bot (radius 24, 4000 tiles) to the nearest off-screen, free, safe tile, its
   path walked as is; (3) **`home`** -- the old `goToWithDoors` to the home tile. Walks are issued at
   most 60 steps at a time without the leisure pause; any queued walk whose remaining steps cross a
   floor change / teleport / MoveEvent cell is dropped (`leave-hazard`). The leave tile is given up
   when it is reached while the bot is still in view (`reached_in_view`), an observer can see it
   (`tile_in_view`) or the bot makes no step for 4 s (`stuck`; a stalled retrace switches the bot to
   `walk`); the next plan excludes every tried tile (radius 2) and wants a margin 2 tiles wider per
   re-pick (up to +8). A bot the leave logged out is refused the plain proximity wake for 30 s
   (round 17: re-woken 0.2 s after the logout); named / cast / roam / burst / party wakes pass. **Hard cap 60 s** after
   the trade ended: off-screen (margin 0) -> hibernated anyway, else the record is released to the
   normal AI (the ordinary hibernation loop retires it later). Either way the record is gone, so
   the player is never held by a bot that is done.

- **Pair limit:** at most `botTradePairLimit` (3) completed trades per (bot, player), every kind
  of trade counted, in memory (lost on reload). Over it: `pair_limit` line / `why=pair_limit`.
- **Kept from slices 1/2:** budgets, credit, cooldowns, combat/PZ/damage refusals. Combat during a
  delivery releases it to the normal AI (`release ... why=combat`).
- **Telemetry:** `[TRADE_DELIVERY] start ... landing=(x,y,z) inview=0`, `arrive ... approachMs=`,
  `offer ... bundle= price= cap_boost= -> await_pay` (or `-> failed|retry why=`), `end ...
  outcome=done|scammer|player_cancel|unreachable|... -> leaving`, `bundle-drop ... refunded=`,
  `logout ... home= offscreen=1 leaveMs= repicks= totalMs=` (or `logout refused` + retry), `release ... why=`.
  #459: one `[TRADE_DELIVERY] leave bot= player= outcome= at= offscreen=0|1 leaveMs= repicks=
  viewers= home= -> hibernated|released [why=cap|leave_timeout|leave_timeout_logout_refused]` per
  finished leave (acceptance: `offscreen=1` on every `hibernated`, leaveMs p95 < 30 s), and
  `[TRADE_DELIVERY] leave-repick ... why=reached_in_view|stuck|tile_in_view from= old= new= via=retrace|walk|home
  margin= repicks= leaveMs= steps=` per re-pick. #463: `leave-plan ... via= steps= trail=` (first plan of a
  leave; `trail=-1` = no retrace; #473 `bridges=`), `leave-hazard ... -> walk dropped`, and `leave-jump from= to=` (warn: the
  bot changed floor / moved over 2 tiles OFF the walk it was given while leaving; acceptance 0; a
  fast move along the walk counts `leave_bridge`). `trade deliveries` adds
  `leave_plans=retrace:N,walk:N,home:N leave_hazard= leave_jump= rewake_held=` and #473
  `fc_reset= fc_stuck= hold_wake= awake_accept= trail_bridge= trail_break= leave_bridge=`
  (acceptance: no `unreachable` with the bot frozen on its landing, `deal_failed why=not_hibernated` 0,
  `trail_break` well under `trail_bridge`). Counters:
  `/cavebot trade deliveries` and the `delivery` group of `/cavebot trade status`.
- **Test hooks** (names split on `;`): `/cavebot trade deliver <bot>;<player>;<wtb|wts>;<item>;<count>`,
  `trade pm <bot>;<player>;<text>`, `trade deliveries`, `trade pairs <bot>;<player>`,
  `trade pairreset <bot>;<player>|all`; #473 `trade fcstale <bot>[;approach[;N]]` (a stale fc=4 on that bot now, or on its next N approach ticks) and
  `trade proxwake <bot>` (one plain proximity wake offer).
- **Not built:** LFG (#451); bot inventories stay seeded/temporary (#426).

### 8d. World Chat team-finding (#451)

A real player's World Chat line such as **"looking for ed, ms"**, "lf ek for hunt", "need sd ms",
"lf 2 ek 300+" adds bots to that player's party (`bot_lfg.cpp`, words/limits/lines in
`data/bot_chat/lfg_talk.json`, rule based, no LLM).

- **Parse:** a trigger (`lf`, `lfm`, `need`, `looking for`, `any` ...; or `needed`/`wanted` after the
  vocations) plus at least one vocation (ek/knight/blocker, ed/druid/healer, ms/sorc, rp/pally,
  em/mk/monk, plurals), no excluded word (`wts`, `set`, `rune`, `guild` ...). Counts: `2 ek`, `two
  eds`, `2ek`, `ek x2`; at most `max_per_line` (4). Level hint: `300+`, `300-400`, `lvl 300`, or a
  bare number >= 8; a minimum alone means min..min*3/2, no hint = the /party band. Vocations only
  before a prefix trigger (`ek 300 lf team`) = the player offering himself, not served.
- **Recruit:** the existing `party create <id> <voc> [min,max] near` once per wanted bot, so one
  missing vocation does not undo the others. Same ranking, wake and walk-in as /party (off-screen
  proximity wake, in-view guard, human-led enrolment); `near` (only LFG passes it) ranks by
  distance to the player within a tier, IDLE and DWELLING sharing one tier.
- **Reply:** each recruit PMs the player after a 2.5-6 s typing delay, staggered (`lines.joined`).
  Bots never post in a channel.
- **Refused** (`-> none why=`): `murderer`, `not_leader` (in someone else's party), `cooldown`
  (60 s per player), `rate_hour` (10/h), `channel_rate` (3 s per channel), `party_full` (4 bots
  led by the player), `level_hint_far` (hint beyond 3x/÷3 the player's level), `no_bots`.
  A refused LFG line is still consumed (the trade router does not answer it).
- **Hook:** the #72 public-channel hook (`trade hear`) asks `lfgHear` first; a line without a
  vocation ("lf boh", "need 100 sd") goes on to the router unchanged. No core change.
- **Commands:** `/cavebot lfg on|off|status` (default = `_meta.enabled`, reset at every engine
  load), `/cavebot lfg hear <player>;<text>` (test hook, World Chat), `/cavebot lfg parse <text>`,
  `/cavebot lfg parsecheck` (30 cases, one journal line each).
- **Telemetry:** `[LFG] talk loaded ...` at engine load; `[LFG] heard player= lvl= chan= text= vocs=
  hint= -> recruited n=got/asked bots=Name(EK 312),... [short='<voc>: <party reply>']` or `-> none
  why=...` (max 1 `none` per second); `[LFG] sent bot= player= via=pm line=`; `[LFG] dropped ...
  why=player_gone|bot_gone|left_party`.

---

## 9. Equipment, forge & item drops

- **Equipment** is assigned per **level + vocation** (`data/bot/authored/equipment.csv`, keyed by
  base vocation 1 MS, 2 ED, 3 RP, 4 EK, 9 MK): `equipBot` uses the HIGHEST row at or below the
  bot's level (walk-down clamp 2000). MS/ED/RP/EK have a row for every level 1-500 plus endgame
  band rows at **900** (soul war / primal / sanguine set) and **1300** (same, with the grand
  sanguine weapon and, for the sorcerer, the arcanomancer regalia) (#476); monks are authored
  as bands up to 900 (grand sanguine claws).
- **Level shape.** The seeded pool (before `botMinLevel`/`botMaxLevel` scale it: with the
  shipped maximum of 1300, 82 at 8-99, 692 at 100-799, 223 at 800-1300) runs level 8-1800: 50 at
  8-99, 610 at 100-899, 310 at
  900-1699 and 27 at 1700-1800, each band split roughly evenly over the five vocations
  (`tools/bot_population_generator/generate.py` `LEVEL_TIERS`, applied in place by
  `database/bots/28_bot_level_redistribution_1800.sql`). Skills and magic level stay a flat 100
  at every level.
- **Forge tiers** are applied up to a cap (tier 6, from level 1050), and gear carries
  **imbuements**, so bots look and fight like geared players.
- **Hunt-aware protections (#515).** At the leader's TRAVEL_TO and PATROLLING start, the protection
  imbuements on armor, shield and legs are swapped for the elements the hunt's monsters deal, for
  the leader and each awake party member. A real player re-imbues for each hunt in the same way.
  Critical, life leech and skill imbuements are kept. The damage by element of every monster is
  parsed at load from the datapack's `monster/**.lua` `monster.attacks` table
  (chance x average damage / interval). The monster set comes from the script's targets or, for an
  attack-all script, from the live monsters around a sample of its patrol waypoints. Journal lines:
  `[HUNT_PROT] profile script= prot=a,b dmgPerSec=` once per script, and
  `[HUNT_PROT] apply bot= removed= added=`. The Soul War results match the player guides:
  Inferno death > fire, Furious Crater energy > holy, Rotten Wasteland holy > earth,
  Ebb and Flow ice > earth, Mirrored Nightmare holy > ice.
- Bots keep an active **dwarven ring** equipped (decay frozen for bots).
- **Item drops (fidget)** — occasionally a bot drops a low-value item near itself
  to leave "litter" that makes areas feel used. Controlled by `botFidgetChancePct`,
  `botFidgetInterval*`, and `botFidgetMaxItemValueGp` (only cheap items; scattered
  to a nearby reachable tile).

---

## 10. Houses

- Bots own houses and furnish them; layouts are snapshotted so they can be
  restored exactly.
- Real players can take over a bot house with the player-facing command (§12):
  claim ownership or sub-ownership. When a claimed/sub-owned house is later
  released or vacated, a globalevent (`BotHouseReclaim`) returns it to its bot and
  restores the original furniture verbatim.
- **House visits (#480).** A visit walk ends ONLY through the house's own exact-tile arrival
  (`tryHouseArrival`: on the tile, or the `botHouseSettleSec` deadline once inside), the stale-walk
  guard or a giveup -- never through the generic 3-tile POI arrival, which used to declare the visit
  "arrived" while the bot was still closing the last tiles and leave the run orphaned in APPROACH.
  A live run whose bot leaves IDLE-with-a-walk / DWELLING ends `reason=interrupted` (the virtual twin
  already ended such runs `virtual_interrupted`). Every `[HOUSE_VISIT_END]` reason that clears the
  walk also clears its city-route key (`pendingNavDest`).
- **Bed sleep timed wake (#480).** A sleeper is frozen (no virtual sim) until its timer wakes it.
  That wake is explicit, like `bed wake`: it passes the density cap, including the hard no-wake band
  beyond `botDensityCapMidRadius` of every player (it used to be refused there every 5 s, so a bot
  could sleep 2008 s of a rolled 1046 s). `[BED_SLEEP] wake ... slept= planned= lateS=` -- acceptance:
  `lateS <= 5` on every timed wake; a `[BED_SLEEP] wake-deferred` run longer than one retry names a
  refusal outside the density gate (debug isolation, poisoned data).
- **Bed sleep while watched.** A nap works in front of players and cast viewers, like a player
  logging out in bed: `startBedSleep` no longer refuses a cast-watched bot, the body stays on the bed
  >= 1.5 s and the awake AI does nothing meanwhile (`processBot` returns for a `bedSleepers_` bot, so
  it is never walked off the bed), then `hibernateBot` takes it off with path `bed`, which passes both
  the in-view and the viewer guard; its teardown disconnects the viewers, so the cast ends when the
  body leaves (`[BED_SLEEP] cast-ended viewers=N`) and comes back on the wake. A nap is refused for
  a human-led or assembling party member, an open trade, a guild-assist ally and under keepawake
  (hibernation would refuse it later). `[BED_SLEEP] start ... seen= viewers=`. Bed logouts (time-of-day
  population) reuse all of this.

**Virtual house visits (#492).** House visits (`bot_house.cpp`: idle, hireling, dummy, locker, shrine,
bed) used to be awake-only, and >= 98 % of rerolls are hibernated, so with nobody online houses stayed
empty. Now a hibernated bot is offered the house POI too; when it wins, `beginPoiWalk` hands it to
`virtualHouseArrive` instead of a walk: it is placed on the claimed tile at once, DWELLING for the rolled
idle window (`botHouseIdleMinSec..MaxSec`), claims held to the end + 60 s, and the rolled mode kept as
INTENT (`HouseRun::virtualBorn`; an approach carried into hibernation becomes virtual-born too, and
`hibernateHouseVisit` no longer downgrades either to idle). `virtualTickVisitRuns` ends it on time. A wake
inside the window materialises it on the tile (an ambient wake whose house tile is on a viewer's screen is
held, as every busy visit is: `[INVIEW] wake held`) and `applyHouseBodyActivity` gives the body the
activity: dummy -> exercise training, bed -> `startBedSleep` (lies down, the body hibernates on the bed,
the bed sprite shows the sleeper; `bedSleepRefusesWake` keeps the proximity loop off it until the sleep
timer), hireling/shrine -> faces it (no greeting), idle/locker -> nothing. **Boot:** of the boot warm
start's non-hunt share, 40 % (`BOOT_WARM_HOUSE_PCT`, a constant) start part-way through a house visit of
their town (`bootWarmHouse`, picked from a random house entry; `[BOOT_WARM] kind=house`), the body
activity applied at once. Telemetry: `[VHOUSE] start bot= house= town= mode= secs= why=reroll|boot`,
`[VHOUSE] wake ... mode= action=train|bed|face|idle [note=off_tile|train_failed|bed_failed] why=`
(`[VHOUSE] body` at boot), `[VHOUSE] wake ... action=held`, `[VHOUSE] end ... reason=`, and every 5 min
`[VHOUSE] 5m starts= boot= towns= wakes= beds= trains= faces= held= ends= inHouseNow= bedSleepersNow=`.
Acceptance: after 30 min with no player online, `starts` > 0 with `towns` >= 3; a wake into a house logs
its `[VHOUSE] wake ... action=` line in the same tick as `Woke bot`.

**Getting out of a house.** A 500-bot soak on a DB with the house furniture restored (`tile_store`)
had bots wedged in furnished houses. Three causes, three fixes:
- *Furniture is a wall.* The bot A* passes movable solid items because the bot pushes them aside,
  but nobody may push furniture out of a house (stock `Monster::pushItem` refuses house tiles too), so a
  path through it stalled on the first piece. `Map::canWalkTo` (our `FORK(bot)` hunk) and the creature-blind
  adapter now read a solid house tile as a wall for a bot.
- *Never placed where no walk out starts.* `houseExitReach` (bot_house.cpp) floods a house's entry floor
  from its exit position over live tiles (solid = wall unless it holds an openable door, FC / teleport =
  wall, 8 neighbours, 5-min memo). The visit picker (idle, dummy, locker, hireling, shrine, bed) and the bed
  logout only use tiles that flood reaches, so the boot warm start and the virtual arrival can no longer
  put a bot into a sealed room. Other floors of a house are "unknown" and left alone.
- *Walk out to the exit first.* A planner walk from inside house H to anywhere outside H walks to H's exit
  position first (`houseExitLegTarget`, `PLAN: inside a house -- walking out to its exit`), so the door BFS
  always finds the house door. A far target used to go to the floor-hop tier, whose door search did not
  reach that far: the leg had 0 doors and the bot stood at the closed door ("queued nothing").
- *House exit guard* (`houseExitGuard` / `houseExitOnWake`): a bot stands only in a BOT-owned house, and only
  where a walk out starts. Hibernated (a wake about to place it): moved to the house exit position before
  the landing is chosen, so the in-view guard places it as any other wake (`how=wake_entry`). Awake (every
  5 s, at activation, on a `[NAV_WEDGED]` on a house tile for 13 s+, or after standing still 45 s in a house
  while it wants to move: a walk, a planner walk, a route, a hunt or a trip, not DWELLING, no visit, no
  event run; an NPC dwell in a shop house does not count): `alana sio "<own name>"` (house_kick.lua: everyone may cast it on
  themselves; the house exit), engine teleport if the spell is refused, but only while no real player or
  cast viewer sees the bot or the exit, else it waits (`how=held`). Pinned bots, bed sleepers and bots with a
  pending rescue are left alone.
- Telemetry: `[HOUSE_EXIT] bot= guid= house= reason=boxed|foreign|wedged how=spell|teleport|wake_entry|held|failed
  why=activate|tick|wedged|still|wake from= to=` (held: once a minute per bot) and, every minute,
  `[HOUSE_EXIT] 60s boxed= foreign= wedged= spell= teleport= wakeEntry= held= failed= exitLegs= | total= memo=`.
  `/cavebot <bot> houseexit [x,y,z]` prints the verdict for a tile; `houseexit scan` counts the idle tiles
  of every bot house that no walk out reaches.
- Acceptance (city soak, 15 min, 500 bots): 0 `[NAV_WEDGED]` lines on a house tile, `failed=0`, and no
  `how=spell|teleport` while the bot or the exit is on a watcher's screen.

---

## 11. Cast (spectator) system

- A character broadcasts with **`/cast on`** (and `/cast off`). Bots broadcast
  automatically.
- Spectators connect with the special account name **`@cast`** (no password) and
  pick a live character from the list — including hibernated bots, which **wake on
  click**. Works through the MyAAC `login.php` web login (protocol 13+/OTClient).
- Viewers are numbered and read-only; the caster sees viewer chat in a dedicated
  color.

---

## 11b. Ambient roam

Bots materialise on a vetted tile just outside a player's viewport, walk between random reachable
tiles near them — across floors, through the normal planner and floor-change machine — dwell at each
stop, and are hibernated back to where they came from when the player leaves.

This is the **supply** side of liveness. Hibernation-wake and proximity weighting are both *demand*
side: they react to where bots already happen to be, and do nothing when none are nearby. Roam puts
a cast on stage where the player actually is.

**It does not compete with organic wakes.** Roamers draw on `botRoamReserveSlots` (3) EXTRA density
slots per ring, and the organic arm of the cap subtracts them, so ordinary proximity wakes keep
their full budget. At the live config that means inner 3+3 and mid 10+3, of which at most 3 are
roamers.

**Time of day.** With `botPopulationTimeOfDay = true` the roam limits and the density caps
scale with the hour's population fraction (minimum 1 roamer per cluster); see the time-of-day population
entry in §2 and the `[ROAM_CURVE]` line.

There is **no new `BotAIState`** — a roamer is an ordinary IDLE/DWELLING bot to every other
subsystem, which is what gives it combat, chat, supply and hibernation for free. The session lives
in a per-guid side table like the fishing run and the house visit.

### Staying away from hunts

Two suppressions, both driven by the **claim command and nothing else**. A player hunting without
claiming is invisible to all of it, and `/cavebot release` clears it.

* A cast-watched bot in `HUNTING`/`PATROLLING` (or `PARTY`/`PATROLLING`) stops attracting roamers.
* A player who claimed a hunt and is **outside a town** stops attracting roamers, *and* stops the
  hunt selector steering bots toward them — which by default it actively does, since candidate
  spawns are weighted by proximity to anchors.

The flag is stamped on **every** claim invocation, before the resolution and cooldown checks, so a
spawn the engine does not know about still counts. Claims and the flag both last an hour, and both
are cleared by `release`, by logout, and by `/cavebot reload` (engine state — worth knowing when
testing).

### What counts as "in town"

Three rules, cheapest first; any one is enough. Check any tile with `/cavebot intown x,y,z`.

1. **Protection zone** — the game's own marker for safe ground.
2. **Temple plaza** — within `ROAM_TOWN_RADIUS` (25) of a town temple, on a floor compatible with
   that town's street level from `getCityWalkZ()` (above street outright, below only when PZ).
3. **NPC cluster** — two or more NPCs within 30 tiles on the same floor.

Rule 3 exists because the towns table cannot describe everywhere. Marapur is town 28 with a recorded
street level of z7, owns zero city-POI rows, and spreads across z2/z4/z5/z6 — rules 1-2 alone put a
player standing in its centre out in the wild. Rule 2's radius is deliberately small: at 60 it
called a player hunting 46 tiles from a temple, with no PZ and no NPCs, "in town".

### Telemetry

The 60s `[ROAM]` line carries sessions, legs, arrivals, gate reasons, release reasons and
`huntRepel: pts= eval= rejected=`. Read the last three together: `eval=0` while `pts>0` means the
repel gate is never consulted; `rejected=0` while `eval>0` means it is consulted but never bites.
Both are states this feature has genuinely been in.

Bot status text reads `AMBIENT ROAM - <task>` (walking to a tile, idle with the remaining dwell,
fighting a named monster, leaving, suspended) plus the leg number.

Full design and defect history: `implementation_plans/BOT_AMBIENT_ROAM.md`.

### 11b-1. Placement guards: where no bot appears

A bot never appears where a real player would not expect another player. One predicate,
`placementRefusal(bot, pos, rules)` (`bot_placeguard.cpp`), answers for every placement path; each
path picks its rules:

| rule | tile | roam anchor | roam staging/legs | wake landing, in-view staging, party staging |
|---|---|---|---|---|
| boss | Lua zone `boss.*` / `fight.*` (every BossLever room) | yes | yes | yes (quest walkthroughs exempt) |
| tp room | `inview tpscan` closed room (not the Adventurer's Stone hall) | yes | yes | no (hunters arrive there by teleport) |
| nologout | `TILESTATE_NOLOGOUT` | yes | yes | yes (quest walkthroughs and hunters on their own route exempt) |
| dense | 3+ non-summon monsters within ~7 tiles, same floor, not PZ (4x4-cell cache, 3 s) | yes, held 60 s; plus the 30-tile keep-out | yes (not a retiring leg) | no (hunters belong in spawns) |
| dawnport | the Dawnport islands (flood from the town 1/2 temples) for a bot above level 8 | -- | yes; a Dawnport anchor only recruits level <= 8 | yes |
| city | outside every city area of the world area index (below), when `botAmbientCitiesOnly` is on | yes | yes (not a retiring leg) | IDLE/DWELLING bots only (not quest, Adventurer's Stone, party hunt, raid, gang, event) |

Dawnport also: hunts of towns 1/2 are capped at `max_level` 8 at load, and a 10 s sweep sends an
above-8 bot found on the islands to its home temple (hibernated: snapped; awake: rescue teleport).
Town picks, POIs and recovery routes already exclude Dawnport (no bot data: `isServiceableTown`).

Telemetry: `[ROAM] anchor_refused id= why=` / `anchor_eligible` on each transition; the 60 s
`[ROAM] guard anchor: ... | stage: ... | gated: ... | leg: ... | recruit_dawnport=` line; the 5-min
`[PLACE_GUARD] 5m refused=N <path>.<reason>=n ... | anchors_now ... | dense_scans= us= |
dawnport_evicted=`; `[PLACE_GUARD] dawnport evict bot= lvl=`. Thresholds: a player in a boss room,
on a no-logout tile or in a dense spawn shows `anchors_now <reason> >= 1` and zero `[ROAM] injected`
for him; `placeguard dawnport` must report `bots_above8=0`. Command: `/cavebot placeguard [status |
dawnport | at x,y,z [level] | scan x,y,z [r] | rebuild]`.

### 11b-2. City areas and the world area index

**One lookup for "where am I".** `WorldAreas` (`src/game/zones/world_areas.cpp`, singleton
`g_worldAreas()`) is a raster of 32x32-tile blocks over the Discovery System footprints
(`data/scripts/discovery_geometry.lua`, generated from the client's Cyclopedia subarea masks; the same
data that prints "You have entered/left <area>"). `discovery_system.lua` hands its `SUBAREA_LIST` to
`WorldAreas.register` (`data/scripts/lib/world_areas.lua`) at load: exact subareas (floors 0-7 unless
overridden) are rasterised, the underground approximations stay boxes. The Lua side also marks which
subareas are cities (`WorldAreas.CITIES`: 20 towns, Thais .. Candia) and adds `CITY_BOXES` for city
parts the client masks do not cover: hand rows (Kazordoon z2-4 + z8-12, Edron depot/temple z8-10,
Ankrahmun temple z8, Krailos z6-8, Roshamuul town, Ab'Dendriel's shops z8, Edron's magic tower z3-6,
Venore's halls z6-11, Svargrond z4/z6) and a GENERATED block (a maintainer script
over a whole-map navdump: every PZ/house room inside a town envelope on any floor -- basement and
harbour flats, upper floors, depots under the town -- dilated 2 tiles when spawn-free, plus the room
around each shop/bank NPC there; no box holds a hostile spawn; rerun with `NAVDUMP=<dump> --apply`).
A city box wins over a non-city footprint in `find()` too, so music and "which area" say the town on
those floors; boxes are bucketed on a 64x64 grid. A maintainer script is an offline mirror
of `find()`/`isCity()` (used by the generator; `navmap.py x1,y1,x2,y2 z` draws a floor). Lua: `Game.getWorldArea(pos)` -> `{subId, mainId, name, approx, city}`.
Startup logs `[WORLD_AREA] index built ...` and `[WORLD_AREA] coverage temples_in_city=N/M outside: ...`.

**The city rule.** `botAmbientCitiesOnly` (config.lua, default true; `/cavebot botcfg` "WORLD_AREA
keys") adds `PG_CITY` to the ambient rules: a roam anchor outside a city area recruits nobody, roam
staging and non-retiring legs stay inside, and an IDLE/DWELLING bot woken outside a city lands on the
next city tile of the wake ladder or the temple fallback (`[WAKE_TEMPLE_FALLBACK]`). Hunters,
travellers, quest walkthroughs, party hunts, raids, gang members and event runners never get the rule.
Idle wander too: the dynamic idle spots of a POI pick (boat stroll, NPC visit, fishing) are offered only
inside a city (`idle_spot=` refusals), and an ambient bot whose reroll would dwell where it stands outside
a city (a hunt just ended out in the field) walks to a POI of its town instead (`[PLACE_GUARD] city
dwell_redirect bot= reason= pos= area= poi=`). Authored POIs (depot, temple, boat) and house visits are
left as they are (city-like even where the Cyclopedia footprint misses them).
Off = the earlier behaviour. The rule is inert until the index is built (`index=not-built`).

Telemetry: the 5-min `[PLACE_GUARD] 5m city on= | placed/outside: roam_stage=a/b roam_leg=a/b
wake=a/b | refused city: anchor= stage= leg= wake= inview= idle_spot= | dwell_redirect= no_poi= |
anchors_now eligible= outside_city= | index=` line (acceptance with the key on: every `outside` is 0), the per-path `.city=` refusals in the
`[PLACE_GUARD] 5m refused=` line and the 60 s `[ROAM] guard` line. Command: `/cavebot placeguard city
[reset]` = totals since load plus every awake ambient bot outside a city right now; `placeguard at x,y,z`
also shows `idle= city= area=`.

**Area music.** `data/scripts/globalevents/area_music.lua` uses the same index: a real player
(or a bot with cast viewers) who enters an area hears its MusicTemplate track (server 0x85, type 1)
2-5 s after arrival, never a track heard in the last `areaMusicCooldownMinSec`..`MaxSec` (600..1200 s,
then it repeats in the same area), and never while in fight / PZ-locked (re-checked every 5 s).
The cooldown keys are read when a track plays, so `/reload config` (needs `allowReload = true`)
applies to every track played after it; a running cooldown keeps its end (`/areamusic reset <player>`
clears it). The change is logged once: `[AREA_MUSIC] cooldown config changed a..b -> c..d`;
`/areamusic stats` shows the live `cooldown_cfg=`. "Quirefang and More" plays in Quirefang, Krailos,
Vandura and Roshamuul (confirmed); MusicTemplate ids 31/33/34/35 have no public area yet (unused).
Throne rooms and boss lairs (MusicTemplate type 2) play at once. Track table: `WorldAreas.MUSIC_BY_MAIN` /
`MUSIC_BY_SUB` / `MUSIC_BOXES`. City ambience (`data-otservbr-global/scripts/custom/ambient_sounds.lua`,
`areaAmbienceEnable`) loops day/night ambience in six cities. Telemetry `[AREA_MUSIC] player= area=
track= reason=arrive|repeat|cooldown|battle`, `[AMBIENCE]`; GOD command `/areamusic where [player] | reset
[player] | play <id> | stats | send x,y,z <player>`. Harness: the perceive tap emits `see_anthem kind=music|ambience
id=` (scenarios in the issue).

## 11c. City-route detour splicing

Authored city routes are frequently the naive concatenation of two legs joined at a POI.
`farmine|carpet~depot` *is* `carpet~temple` + `temple~depot`, tile for tile, so a bot walking from
the magic carpet to the depot went **down into the temple at z11 and straight back out** on every
trip. `roshamuul|boat~depot` has the same shape, and so does every runtime multi-hop chain, which
concatenates its legs at the shared POI.

Splicing removes that. At load, every authored route is scanned for a span that **leaves the floor
and returns to it**, and if the bot can simply walk from the waypoint before the excursion to the
waypoint after it, the interior is elided. Live: **78 of 1810 routes spliced, 248 waypoints
removed, in 0 ms.** Thais and Ankrahmun come out untouched.

### What may be elided

A window `W[i] … W[j]` is a candidate only if:

1. `W[i]` and `W[j]` are on the same floor and within 10 tiles (Chebyshev);
2. `W[i]`, `W[j]` **and** every interior waypoint is *plain* — `NODE` or `STAND`, `itemId == 0`,
   `extraData` empty. That protects `USE_WITH`/`LADDER`/`DOOR`/`NPC_INTERACT`/`TELEPORT` and the
   shrine-return and ice-fishing markers that ride `extraData`. The **anchors** are constrained too,
   not just the interior: otherwise a window ending at a `USE_WITH` could elide the positioning
   `STAND` right before it, which is a real shape in the Farmine carpet route.
3. at least one interior waypoint is on a **different floor** — the z-excursion rule. Without it the
   pass also "shortcuts" same-floor stretches, and measured over the authored data that meant 385
   splices instead of 199, straight-lining through Venore swamp and cutting corners through
   Ankrahmun blocks;
4. the elided span costs at least 8 more than the jump, counting a floor change as 8.

`W[0]` and `W[n-1]` can only ever be anchors, never interior, so a route always still starts at its
source and ends at its destination.

### The two map-backed gates

Both are **Player-free**, which is a requirement rather than a convenience: `loadCityRouteCore` runs
for hibernated bots too, so a gate needing a Player would splice for awake bots and not for
hibernated ones. It also rules out the real A\* kernel — `Map::canWalkTo` returns `nullptr` for a
null creature, so `botnav::findPath` with no creature calls every tile unwalkable.

* **reachability + savings** — an 8-connected BFS (`botSpliceStepDist`) returns the walk's *step
  count*, and the jump must be reachable and cheaper than what it replaces. The predicate is
  stricter than the ordinary flood: it rejects **any** door-table tile (open ones too) and **any**
  house tile. A spliced gap is walked by the plain-`goTo` branch, which never opens doors for NODE
  waypoints, so a splice across a door would stall the bot for 30 s per trip forever.
* **directness** — the walk may cost at most twice its straight-line distance, rejecting gaps that
  are reachable only by winding around.

Every rejection is conservative: the route is left exactly as authored.

**Line of sight was tried as a third gate and removed on measurement.** Audited across all 19 towns,
`isSightClear` rejected 16 windows that nothing else rejected — and all 16 looked walkable, several
with a walk cost *exactly* equal to their straight-line distance, one confirmed by `/cavebot route`
at 13 tiles. Meanwhile it *passed* 60 gaps that were not walkable at all. `BLOCKPROJECTILE` is the
protobuf `unsight` flag, so a parapet beside the line blocks sight while the walk steps around it:
sight and passage are different questions. It is still computed and printed by the audit command so
the evidence stays visible.

### Scope

Splicing happens inside `loadCityRouteCore`, the single choke point for city-route walking, so awake
and hibernated bots get an identical list. That covers **city routes, travel legs, and navigate/POI
walks**, including the hunt PREPARING phase's depot and shop walks, which are city routes that
happen to run during a hunt.

Hunt and quest **script** waypoints — `travel_to`, `patrol`, `travel_from` — are walked by
`followWaypoints` directly, never pass through `loadCityRouteCore`, and are untouched by
construction. Adventurer-stone routes are excluded too, and must stay excluded: that path resumes by
absolute index into its own list.

Authored pairs are precomputed at load; multi-hop chains are per-bot randomised, cannot be
enumerated, and splice once on first use. Nothing ever mutates the route graph itself — `/cavebot
csv` dumps it directly and its parity gate is byte-identical output.

### Tuning and rollback

The constants live at file scope in `bot_zgraph.cpp`, **not** in `config.lua`: there is no
deployment in which walking into the temple and back out is wanted. `BOT_SPLICE_ENABLED = false`
restores the previous behaviour exactly, at the cost of a rebuild and restart rather than a config
edit.

### Auditing

`/cavebot splice <townId>` splices a **copy** of every route in a town and reports what would change
and what was declined, naming the gate that declined each window. `/cavebot splice <townId> <src>
<dst>` runs the full resolution including the multi-hop fallback, so a chain splice spanning a join
POI can be checked. Both are read-only. In audit mode every gate is evaluated rather than
short-circuiting — a short-circuiting audit is what hid the line-of-sight problem on the first run.

`tools/bot_route_splice/report.py` gives the offline geometric candidate set (rules 1-4 only, no
map, so a strict superset), with `--route` for a before/after waypoint dump.

Telemetry: one `[SPLICE] precomputed …` inventory per boot, plus a periodic `[SPLICE] N route(s)
spliced` line — both unconditional, no verbose mode needed.

## 11d. Simulated votes (`BotVotes`)

Bots take part in the world's votes and shared event goals without being awake. `data/scripts/bot_events/vote_sim.lua`
rolls every open poll once per minute of real time; a hit adds one vote to the tally a player's vote goes to. No bot is
woken, moved or changed, and no `Player` object is used. Bots that are awake at an event keep counting on top.

| Poll | Open | One vote | Default chance | Bots alone |
|---|---|---|---|---|
| `oramond` | always, counted every 14 days | one vote on a topic and option | 1.5 %/min | ~302 votes per count |
| `colours` | Colours of Magic (8 days) | one vote for a wizard | 1 %/min | ~115 votes |
| `bewitched` | each 8 h phase | one ingredient of 200 | 50 %/min | a phase is full after ~6.7 h |
| `lullaby` | Demon's Lullaby (7 days) | one returned infant of 500 | 5 %/min | ~504 |
| `vintage` | Autumn Vintage (7 days) | one load of 40 | 0.4 %/min | ~40 |
| `anniversary` | Tibia Anniversary (3 days) | one old rag of 30, none during party time | 10 %/min | a party every ~6 h |

- **Time.** The world KV `bot-votes`/`<poll>` holds the unix time up to which a poll was rolled. Minutes the server was off
  are rolled at the next start (the number of hits is drawn, so weeks cost one clock write and at most one write per
  option). Only minutes inside the running count are used. A poll that is off forgets its time: nothing is made up later.
- **Order.** A count whose time is over gets its last votes right before it is counted: `OramondVoting.onBeforeCount`
  and `AnnualEvents.onBeforeCount` (also at a Bewitched phase end). Votes of whole Oramond periods in which the
  server was off are dropped, as nobody counts those periods.
- **Tally.** Each event script has one function that the player's action uses too: `OramondVoting.addVotes`,
  `ColoursOfMagic.addVotes`, `Bewitched.addIngredients`, `DemonsLullaby.addReturned`, `AutumnVintage.addLoads`,
  `Anniversary.addRags`. Phase ends, messages, party time and the world win happen there.
- **Config:** `botVotes*` (§13). A text that cannot be read gives one warning at the start and is ignored.
- **Command:** `/botvotes status [poll] | roll <poll> <minutes> | cast <poll> <n> | add <poll> <option> <n>`, without a
  client `bot_commands` `('_global', 'votes status')`. `/oramond botstatus | botvote <n> | botroll <minutes>` do the same.
- **Log (debug):** `[BOT_VOTES] poll= minutes= hits= options=a:n,b:n tally= next=` at the first roll after a start, then at most
  every 10 minutes and only when there was a vote. `next` = when the tally is counted.
- **Test:** `luajit tests/lua/test_vote_sim.lua` (real scripts, simulated clock, KV, schedule and config).

## 11e. Residents of the starter islands

"Rookstayers": a few low-level characters around the NPCs of Rookgaard, Dawnport and Newhaven. They stand near the
NPCs and in the streets, walk from one to the other and greet an NPC now and then. They never hunt, trade, join a party,
a guild or an event, never start a fight and never leave their island. Engine side: `bot_resident.cpp`, rules without game
headers in `bot_residentcore.hpp`; rows and loading: `bot_residents.lua`.

**How many.** `botRookstayersPct` (**2**) percent of the loaded bots *per island*, 1 to 20 each, on top of
`botPlayersOnline`: 500 bots = 10 per island, 100 = 2, 0 bots or 0 % = none. Changed at a restart. With the time of day on
(§2) the hour's percentage applies to them too, at least one per island stays. They have their own count: the
scheduler, the wake limits and the skull limits of the other bots do not see them (`/cavebot population` lists the islands as towns).

**Who.** The account `rookstayers`, found by its name. It counts as ours only while its password field holds the text
`no-login:rookstayers` (no hash, so no login is possible); if a player owns that name there are no residents and one warning
says so. 20 ranks per island, the rank in `player_storage` 22300001; the first N ranks are loaded. A start creates the ranks
that are missing and sets a wrong level again, nothing is ever deleted. Levels 1-8 by rank, rank 10 is a rare 9-20 (Dawnport
9-19). Rookgaard has no vocation, Dawnport the trial vocations from level 2, Newhaven a vocation from level 1.

**Where.** `data/bot/authored/resident_spots.csv`: `island,area,x,y,z,kind,radius,facing,npc,talk`.
- `kind`: `npc` (stands in talk range of `npc` and faces it; `talk` = `hi` greets), `temple`, `street`. `radius` 0-2: how far from
  the spot it may stand. `area` is a label: spots of one label should reach each other, else a warning.
- WALK: a tile within 12 tiles of a spot, walkable, no door, stairs, teleport, step script, action or unique id, no house,
  more than 6 tiles from a hostile spawn. STAND also needs: not next to a door, stairs or something scripted, not the temple
  tile or next to it, not a one-wide passage, not the customer's place at a counter.
- One resident per spot and per tile. A walk never leaves the connected area. A resident on another tile (pushed,
  teleported) steps back, or is put back when nobody looks.
- The check runs at every start; a spot that breaks a rule is left out with a `[RESIDENT] spot ... is not used` warning.

**What they wear.** `resident_equipment.csv`: `island,vocation,level_min,level_max,head,armor,legs,feet,weapon,offhand,ammo,quiver,`
`backpack,bag[,note]`. Every row that fits island, vocation and level is a candidate, the rank picks one, so it is the same at
every start. `quiver` = the arrows in it, `bag` = `3003;3577*2`. Without this file, or with an error in it, there are no residents.

**Awake or asleep.** Woken like any bot near a player, with limits of their own: `max(2, inner limit)` within 7 tiles and
`max(4, middle limit)` within 50, counting residents only. If its place is in somebody's view it comes walking from the
closest tile out of sight; without such a tile it stays asleep. While a player is on the island one more walks into view every
5-15 s until the inner limit is reached. The roam of §11b does not send mainland bots there.

**Attacked by a monster.** It walks to a protection zone of its area, or stays. It never fights a monster. Health and mana come
back slowly. After a death it is back on its island after a second. No death bag.

**Attacked by a player.** It decides like every other bot (fight, flee or ignore), with the same code: `doSelfDefense`,
`doCombat`, `doFleeing`, `doHealing`, spells, potions (with a vocation), hit-back limits, no skull for defending itself. `residentFight` calls them and keeps
three things its own: the steps (`residentFightMove`: checked tiles only, at most 5 from where the fight began, never onto stairs or
another floor), the flight (`residentFlee`: the closest protection zone of its area, else away from him inside the area; no route to
the depot) and the end (5 s without the attacker in sight, or whatever ends the fight of another bot). Then it goes on with its day: no
loot, no hunt. It calls no guild. In a fight it is not put to sleep and not logged out; both wait until the fight is over. An
operator's `hibernate` ends the fight at once, and it wakes up without it.
An attacker who is still PZ-locked counts as an attacker when he comes back into sight, as for every bot (expert PvP).
Who can attack one at all is up to the server: nobody below `protectionLevel` (7) and nobody in a protection or no-PvP zone, which
covers all places on Dawnport and the village of Newhaven. What is left is Rookgaard's streets and Newhaven's library.

**No bot starts a fight there.** `starterIslandPeace` (a fixed box per island, `botresident::onStarterIsland`) is asked by random
PK, vigilante, gang raid (scout, victim, first strike), the return to an old PK victim, guild assist and the `pk` / `pvpvigilante`
/ `gangtest` commands. Bots in a player's party never start one anywhere (`humanPartyPvpBlocked`); here they do not help
the leader or a partner against a player either, each fights only who attacks it. An area spell never hurts a
bystander: the server's expert PvP rule spares him, and where it would not, the spell is not cast (`aoeClipsBystander`). Log: `[PVP_SKIP] reason=starter_island site=...`.

**What is refused.** Party and guild invites, trades, orders by PM or party chat, and every per-bot `/cavebot` command except
`status`, `pos`, `why`, `hibernate`, `wake`, `pin`, `debug` and the log ones.

**Shown.** In the cast list: `login.php` through `bot_active_players`, the in-game list with the residents last (it is cut at 255
names). In `players_online` and on the world map like the other bots.

**Commands.** `/cavebot resident status | list [island] | check | plan <bots>`; `check` lists everybody outside of its area.
**Log.** `[RESIDENT] ... residents loaded` at the start (info), warnings for refused spots; debug: a `60s` line per minute
(`awake/online/loaded` per island, wakes, held, guests, moves, greets, escapes, deaths, attacked, offSet, placed, milliseconds).
`offSet` and `placed` above 0 without anybody pushing = a bug.
**Tests.** `tests/unit/creatures/combat/bot_resident_test.cpp`.

## 11f. Boss raids: the warzones

Every day about 38 bots do three warzones as one group: 1, 2 and 3 of Bigfoot's Burden (Deathstrike, Gnomevil, Abyssador), and then
4, 5 and 6 of the Dangerous Depths (the Baron, the Count, the Duke). One raid runs at a time. Rules without
game headers: `bot_bosscore.hpp` (director, strategies per vocation and boss), `bot_crowdcore.hpp` (walking as a group),
`bot_bosswarzones.hpp` and `bot_bossdeep.hpp` (places of the two raids); engine side: `bot_boss.cpp`.
The quest scripts of the server stay as they are: the bots use the same pads, crystal, wall, dirt and chests as a player.

**Settings** (`config.lua`, section "BOSS RAIDS"): `botRaidEnable`, `botWarzoneTime` (`"21:00"`, or `0` = no daily start), `botWarzoneMinBots` (30),
`botWarzoneMaxBots` (38), `botWarzoneMinLevel` (100), `botWarzoneTankMinLevel` (350, the main tank; the highest free knight is taken). The second raid has its own `botDeepWarzoneTime` (`"21:00"`, or `0`), `botDeepWarzoneMinLevel` (250)
and `botDeepWarzoneTankMinLevel` (450); the numbers of bots are shared.

**A run.** Call (free bots of all cities) -> each one walks to the gnome entrance closest to its city -> meeting in Gnomebase Alpha -> per
warzone: pad, cave, mechanic, portal, boss, back -> reward chests -> everybody leaves through the pad of its own city and rolls its next
task. Nothing resumes after a restart; bots left inside are sent home.

**The daily start.** Local time of the computer. The raid is due only if the server was running when the clock passed the time
(`DailyBell` in `bot_bosscore.hpp`): off, still loading or asleep (no look at the clock for two minutes) = no raid that day, also if it
starts three minutes later. The first two minutes after a start the bots are still coming, a raid that is due waits for that. One raid runs at a
time: what is due during another raid goes 10 minutes after its end, so with the same time for both 4-6 follows 1-3. Too few free bots:
again after 30 minutes, three times at most. A raid by command does not count as the daily one. `/cavebot raid` shows the next start, `/cavebot reloadconfig`
takes over a changed time. Log: `[RAID] warzones 1-3: every day at 21:00`, `[RAID] warzones 1-3: it is 21:00, time to go`.

**Roles.** Main tank, 3 blockers (knights), 2 monks, 8 healers (druids), 12 mages (sorcerers), 12 paladins, scaled to the number of bots. Every
role has its own list of rules per boss, separately for moving, helping and attacking, so a bot can do all three in one moment. The tank
taunts, two healers in turn keep it alive, the others watch the bots near them.
- **Cave:** formation round the tank, one tile per bot, close enough to hit what the tank holds.
- **Warzone 1:** one bot uses the crystal, the group waits at the portal.
- **Warzone 2:** the Infected Weeper is kept at the wall and nobody hurts it; bots stand on the free tiles round it, so its parasites can only
  appear next to the wall, and are killed there. Three of them open it. The weeper sometimes picks
  somebody of the waiting group and walks off; the tank then goes there, taunts it and leads it back to the wall.
  If it is not back after 40 s the group kills it and waits for the next one. Nobody waits where it can see them (11 tiles).
  It keeps six parasites at most: when two or more stand where they do nothing to the wall, the closest bots kill those too.
  Other monsters there (Lost Berserkers) take the tiles that are needed, so whoever is within 7 tiles kills them, with
  single-target attacks only: no chain spells and no exploding arrows there either, they would jump to the weeper. With
  the weeper in the south corner of the column the tank stands beside it (`wall::SIDE`), or no tile is left for a parasite.
  The raid status shows `plugged= cull= team= tank= weeper= parasite=` while the wall stands.
- **Warzone 3:** only the tank steps on the dirt; Versperoth is surrounded, its portal is open for a minute.
- **Boss rooms:** fixed places: tank on the far side, nobody between boss and tank or behind the tank, everybody else in reach.

**Warzones 4, 5 and 6.** Way: pad of the own city, Gnomebase, pad to Kazordoon, Gnome Deep Hub. Bots of Kazordoon walk straight to the
hub's teleport, and at the end they are home when they step out of it. The group forms up in the hub in front of the entrance.
- **Geode:** the boss room opens with 30 crystal fragments and stays open for 8 seconds. The march halts at the big crystal and everybody uses it
  in turn; at the geode the pieces are thrown beside it and two bots put them in, one each per second. The last piece waits until
  90 % stand ready. Fragments left over go along to the next warzone and are taken away at the end of the raid.
- **Dangers:** a lava hole of the Baron and the glowing pipes of the Count show 2-3 seconds before where it will burn. Whoever stands there
  leaves at once, past everything else (`dodge`), also on the way out.
- **The Baron:** Organic Matter and Aggressive Matter first, then Lavas; only the tank stands within 4 tiles of him.
- **The Count:** Ember Beasts first; slimes are held and never attacked, because their death heals him.
- **The Duke:** Fiery Hearts first; nobody hits him while he is empowered.
- **No fire** in the whole raid (spells, runes, wands): most of what lives there heals from it.
- **Magic shield:** above 40 % mana, when health is at 50 % or below, or below 1600 points, because one strike can take 1500.
- **Back:** through the exit of the boss room beside the geode, and from there as a group, like on the way in.
- The server's own locks stay: a geode takes no fragments for 30 minutes after it was full, and a bot can enter each boss room once in
  10 hours. Bots that cannot are not called.

**Walking (`Crowd`).** Bots inside one raid can walk through each other in every PvP mode (`areBossRaidMates`, like bots of one party), because
otherwise the ones who wait wall the others in. They do it only when they must: a member steps on a tile where nobody stands and nobody else is
about to step; it waits a moment, goes round, and squeezes through only if there is no other way.
The steps are chosen one by one, so a member gets a turn every tick inside and within 10 tiles of its entrance (`s_evFastTickUntil`); with the usual two
turns a second it needed half a second per tile.

**Timing.** Every member has its own reaction time and pace, so they do not all attack in the same moment.
**Bodies.** Members open the bodies they pass: the nearest bot takes a body, and only one near its own place in the group. Not while a real
player is in the party. The `end` line counts them (`bodies=opened/seen`).
**Efficiency.** `botWarzoneEfficiencyPct`, `botDeepWarzoneEfficiencyPct` (10-100), see §11g. `skipped=` in the `end` line counts the turns.

**Ownership.** From the pad of the city until the pad home the raid moves the bot: no hunt, no flight, no hibernation, no trades, no party or guild
calls. A real player inside is healed like a member if he has no skull. Secure mode stays on, so area spells never hurt anybody.

**Commands.** `/cavebot raid status | members | start [1,2,3 | 4,5,6 | deep] [weakest] [again] | hold <minutes> [deep] | home | stop | on | off | sweep | trace <bot>`.
`weakest` calls the lowest levels that are allowed; `again` takes the 10-hour lock of warzones 4-6 off the called bots (for tests).
**Log.** `[RAID]`: call, every phase, the boss, deaths and one `end` line at info; every 30 s at debug: who is where, `stacked=` (bots standing on another
one), `shared=` (the same while walking), `near=` (percent close to the tank), `hitting=`. In the `end` line `mostIn100ms=` is the largest number of
attacks in the same tenth of a second, `squeezed=` steps through somebody; warzones 4-6 add `splinters=` (tries at a crystal that gave nothing) and `fed=`. Bugs: `stuck=`, `padFails=` or `takenOutAtTheEnd=` above 0, `stacked=` above 1.
**Tests.** The decision core has no game headers, so complete runs can be played without a server.

---

## 11g. Efficiency: how many of their turns bots use

One number per area; every bot of the area uses that percentage of its turns. 100 = always, and then nothing is rolled or stored.

| Area | Setting | Range |
|---|---|---|
| alone against monsters, residents too | `botHuntEfficiencyPct` | 50-100 |
| team of bots only | `botTeamHuntEfficiencyPct` | 50-100 |
| team with a real player as leader or member (an open invitation does not count) | `botTeamHuntWithPlayerEfficiencyPct` | 50-100 |
| against players | `botPvpEfficiencyPct` | 50-100 |
| seasonal events | `botEventEfficiencyPct`, `"all=80, cake=100"` | 10-100 |
| warzones | `botWarzoneEfficiencyPct`, `botDeepWarzoneEfficiencyPct` | 10-100 |

A bot belongs to the first that fits: raid, event, PvP, team with a player, team, alone.

**The turn.** Where an action is about to go out, the code asks `mayAct(bot, kind, foe)` (`bot_efficiency.cpp`, kernel `bot_efficiency.hpp`). The first wish
of a turn rolls; the answer stands until the turn is over, however often it is asked. Attack and taunt 2 s; heal, potion and magic shield 1 s. Healing
itself and healing others is one turn. There is no limit on lost turns in a row. `turnLost(bot, kind)` only looks; used early to save the choice of a spell.

**Always yes:** out of a fight (`isInFight`), sparring, a player's "heal me" order, haste, buffs, focus and virtue spells, magic walls, equipment, food,
looting, walking, quest and event tasks. The weapon keeps hitting.

**A new place where bots attack, heal, drink, shield or taunt must ask too**, right before the action.

**A lost turn is not a fault:** `chaseTarget` does not walk a ranged bot into melee for it, the hunt's 10 s without damage get 2 s more per lost attack turn, and
the pause meter of `runaway` leaves it out.

**Measuring.** `/cavebot efficiency` and `[EFFICIENCY]` (debug, every 10 min while some number is below 100): per area and percentage the attack casts per fight
minute, seconds below 50 % and 25 % health per fight minute, lowest health, deaths, targets given up, forced melee approaches; per area the turns used.
For tests: `/cavebot efficiency set <area> <percent>`, `/cavebot <bot> efficiency <percent>`, both until the restart.

**Measured (2026-12-30),** 285 awake bots for 22 minutes, a third of them at each number:

| Area | Number | Fight minutes | Attack casts per minute | Seconds below half health per minute | Deaths |
|---|---|---|---|---|---|
| alone | 100 | 430 | 28.6 | 0.0 | 2 |
| alone | 70 | 580 | 19.2 | 0.3 | 8 |
| alone | 50 | 358 | 13.2 | 0.8 | 14 |
| team of bots | 100 | 172 | 25.7 | 0.0 | 0 |
| team of bots | 70 | 83 | 17.1 | 0.2 | 0 |
| team of bots | 50 | 193 | 11.3 | 0.3 | 6 |

A raid on warzones 1-3 at 80: three bosses dead after 29 minutes, 38 bots, no deaths, 80 % of the turns used.

## 12. Command reference

### The server console (`consoleCommands`)

Every GM command can be typed into the server's own terminal, with or without the slash: `save`, `/ban Name,3,reason`,
`cavebot status`. The answer appears there. Besides them: `online`, `shutdown [minutes|cancel]` (warns the players, saves,
stops) and `log bots [level]`.

- **Help.** `help` lists every command in groups with its arguments, `help <command>` shows one, and a command sent
  without the arguments it needs answers with its usage line. `cavebot` alone lists all its subcommands, `cavebot <word>`
  the ones with that text in their name; a mistyped command names the nearest ones. In the game `/cavebot` shows a short version,
  because the client keeps only 100 lines. The texts are in `data/scripts/lib/console_help.lua` (GM commands) and
  `data/scripts/lib/cavebot_commands.lua` (`/cavebot`). A new command has to be added
  to one of them, and a `/cavebot` command also to the tables below.

- The sender is a stand-in admin without a character, so commands about "me" or "here" (`/i`, `/m`, `/goto`, `/pos`, ...)
  answer `needs a character in the game`. `data/scripts/lib/console_commands.lua` holds that list; **a new command has to
  be added there** and to `console_help.lua`, or the console refuses it.
- `consoleCommands`: `"auto"` (default) reads only a real terminal, `"on"` also a pipe or a file, `"off"` nothing. It opens
  no network port. Every command and its answer is in the log (`[Console]`).
- The command being typed stays on the last line while the log runs above it (up key: earlier commands). After a
  command the log waits 5 seconds so its answer can be read; Enter or Esc on the empty line goes on at once. In a classic
  Windows console the log also waits while the window is scrolled up. Windows Terminal and Linux terminals keep the
  position themselves.
- Code: `src/server/server_console.cpp` runs the commands (the dispatcher looks every 200 ms);
  `src/lib/logging/console_terminal.cpp` owns the terminal with a thread of its own, so nothing on the screen ever
  blocks the server. `SERVER_LOG_WINDOW=1` in the environment shows the log there although the standard output goes
  to a file.

### Global — `/cavebot <subcommand>` (no bot name)

**Population & lifecycle**

| Command | Purpose |
|---|---|
| `/cavebot population` | bots per town and state, and the proximity weighting |
| `/cavebot whohunts [hunt or bot name]` | who hunts where: name, level, vocation, phase, kills and party, also for sleeping bots |
| `/cavebot spawns [hunt name\|id]` | the hunts with town, level and the first place of the round; `/botspawn <id\|name>` teleports a GOD there |
| `/cavebot trade [status\|on\|off\|table <id,id,...> [bots]]` | Trade window: counters, runtime kill switch, per-bot buy/sell price table (§8a) |
| `/cavebot trade chat\|router\|scamcall on\|off` | Runtime switches (reset to config.lua at engine load) (§8b, §8c) |
| `/cavebot trade deliver <bot>;<player>;<wtb\|wts>;<item>;<count>` / `trade pm <bot>;<player>;<text>` / `trade deliveries` / `trade pairs\|pairreset <bot>;<player>` | Delivery test hooks: start a delivery without the router, the player's PM to that bot, deliveries in flight, the `botTradePairLimit` counter (§8d) |
| `/cavebot trade hear <ch> <#id\|name>;<text>` / `trade parse <text>` / `trade parsecheck` | Router test hook (only ch 5 is routed; ch 0 = open-trade talk) / what the talk + router parsers read / round-13 parser + wording regression table |
| `/cavebot harness provision <char>;[clear=0\|1;][bank=<gp>;]items=<id>x<n>,...` | test-harness kit: empties the backpack, creates the items, sets the bank (`[HARNESS_PROVISION] ok\|partial\|refused`). Test DBs only (the allowlist), online non-bot `Harness ...` characters only. Runner: `@srv provision kit=trade` |
| `/cavebot schedule on\|off\|status` | enable/disable the time-of-day population scheduler, or show its current target |
| `/cavebot schedule hour <0-23>\|off` | Test hook: pin a fake hour for the time-of-day curve (`off` = wall clock) |
| `/cavebot schedule beds` | bed-logout counters, pending walks, every offline bot a bed names |
| `/cavebot <bot> bedlogout` | diagnosis: run the bed logout for this bot now (live if awake, virtual if hibernated; no roll) |
| `/cavebot reload` | hot-reload the engine (`.so` + data), keeping the current active set |
| `/cavebot reload debug,<Bot Name>` | isolate ONE named bot — every other bot is despawned and kept out (see below) |
| `/cavebot reload debug,<Name A>;<Name B>` | isolate several, **semicolon**-separated |
| `/cavebot reload debug,N` | isolate N **arbitrary** bots (it picks — prefer the name form) |
| `/cavebot reload debug off` | leave debug mode — see the warning below |
| `/cavebot debugisolate on\|off\|status` | engine-enforced debug isolation (set by `reload debug,...` itself; `status` shows pinned/active/despawned/refused counts) |
| `/cavebot wakeproximity off [strict] [<min>]\|on\|status` | #255 **test scope**: `off` = only explicitly named bots wake (see below). Runtime switch, default `on`, back to `on` at every engine load. #261: every `off` is a **lease** (default 120 min, `off <min>` sets 1-1440, a repeated `off` re-arms it) that turns itself back on; `strict` also stops party co-wake |
| `/cavebot inview on\|off\|status` (`inview travel on\|off`: #287 TRAVELING walk-in sub-switch; #315: `inview tpscan [x,y,z [r]]`, `inview test phase\|landing\|at ...`, see §4a) | #275 in-view guard A/B switch, default `on`, back to `on` at every engine load. `on` = no ambient wake materialises a bot on, and no hibernate removes one from, a real player's or cast viewer's screen (see §4a); `off` = the pre-#275 model. Counters `[INVIEW]` in both arms |
| `/cavebot wakez on\|off\|status` | #260 z-aware wake rule A/B switch (default `on`, back to `on` at every engine load); see §4. `status` = burst candidates / z-skipped so far, and (#386) the landing re-check counters `landing reject= alt= hold= kept=` |
| `/cavebot proxcam on\|off\|cap N\|window S\|status` | #303 cast-camera budget for proximity weighting (default on, cap 20 bots, window 600 s; resets at engine load); `status` lists each camera's drawn bots and window time left |
| `/cavebot botcost [status]` / `botcost act on\|off` | #101 per-bot cost watchdog (see §14): counters plus the last 60 s window line. `act` = runtime switch for relocate / rotate out, default `off`, back to `off` at every engine load |
| `/cavebot hibernateall` | hibernate every awake bot (a clean floor before a test-scope run), **except** bots on any real player's or cast viewer's screen and cast-watched bots: they would vanish in front of someone. Reply/journal: `[PROBE] hibernateall hibernated N bot(s), skipped M visible`. The `hibernate_all` test command (`Game.botHibernateAllEligible`) is the same call |
| `/cavebot activity` | what bots choose to do: the configured chances and the real ones |
| `/cavebot guilds [rel <bot>;<bot>] \| assist on\|off\|status \| players on\|off\|status` | bot guilds, their alliances and helping each other (§5a, §5b, §5c) |
| `/cavebot lfg [status\|on\|off\|hear <player>;<text>\|parse <text>]` | bots answering party searches in the World Chat (§8d) |
| `/cavebot event [status\|on\|off\|force <event> [minutes]\|unforce\|spawn pumpkin\|sites]` | bots at seasonal events (`botEvent*` in config.lua) |
| `/cavebot raid [status\|members\|start [1,2,3\|4,5,6\|deep] [weakest] [again]\|hold <minutes> [deep]\|home\|stop\|on\|off\|sweep\|trace <bot>]` | the daily boss raids of about 38 bots: warzones 1-3 and 4-6 (deep) (§11f) |
| `/cavebot efficiency [status\|reset\|set hunt\|team\|teamplayer\|pvp <percent>\|off]` | how many of their turns bots use in fights, with the share of used turns, health and deaths (§11g) |
| `/cavebot lootstats` | corpses opened and items taken (§5) |
| `/cavebot realism` | bots sleeping in beds and hidden rescues |
| `/cavebot shrines [town id]` | imbuing and reward shrines the bots know |
| `/cavebot keepawake on [minutes]\|off\|status` | wakes all bots and keeps them awake (heavy load) |
| `/cavebot reloadconfig` | reads config.lua again, for the settings that are not only read at the start |
| `/cavebot loglevel [trace\|debug\|info\|warning\|error\|off]` | how much the bots write into the log |
| `/cavebot posflush [status\|on\|off\|now\|dump [number]]` | saving the positions of sleeping bots (§4b) |
| `/cavebot audit on\|off\|status\|config\|flush\|watch <bot>\|unwatch <bot>\|kinds <list>\|mark <text>` | a record of everything the bots decide |
| `/cavebot datadump <name>` | writes the loaded hunts, routes and places into files |

> **Party placement (#277):** `chooseSafePartyFollowPos` answers "no position" (x == 0) when nothing safe and
> free is within 5 tiles; it never returns the unvetted centre. Party callers use `choosePartyPlacement`:
> that search, then a safe tile shared with party mates only, then (one-shot sites, or after 15 s) a
> safe tile 6-10 away that can walk to the leader. No position = no teleport: the member keeps its tile
> and the follow net retries every second, so the party never splits. `[PARTY_POS] wait|stacked|wide|resolved`
> (acceptance: every `wait` is resolved, `waitedMs` <= 30000). Test hook: `/cavebot partypos status |
> force <sec 0-120> | probe <bot>|x,y,z`. The staging search's `noPos=` counts candidates dropped for this.

> **Test-scope wakes (#255) — turn this on for every cast-watched or GM test.** With the default model
> every camera and every GM is a proximity anchor: the Lua monitor wakes any hibernated bot within 100
> tiles (any floor), a GM `/goto` or `/town` fires a 100-tile teleport burst, and ambient roam injects
> walkers next to the anchor. A 4-camera test at the Thais hub woke 22-96 bots (#238/#171/#166).
> `/cavebot wakeproximity off` keeps the population and the virtual sim exactly as they are and stops
> only those ambient wakes:
>
> | wake source | with `off` |
> |---|---|
> | Lua proximity loop (`bot_hibernation.lua`, real players + cast-watched bots as anchors) | suppressed (`prox`) |
> | teleport burst (`Game::internalTeleport` of a real player, `probe teleport`) | suppressed (`burst`) |
> | ambient-roam injection (`bot_roam.cpp`) | suppressed (`roam`) |
> | cast camera login by name, `/cavebot <bot> wake`, `probe on`, `wake_all`, `partyhunt` | allowed (`forced`) |
> | debug-pinned bots (`pin on`, `reload debug,...`) | allowed (`pinned`) |
> | the rest of an allowed bot's own party (leader cascade), and party-hunt recruits of an awake bot | allowed (`cascade` / `forced`) |
> | a sleeper's own bed timer (#27) | allowed (`bed`) |
> | population scheduler (`activateBot`) | not a wake — unchanged |
>
> Party co-wake stays on purpose: a party bot without its party is not normal behaviour, and the
> party is bounded by the party cap. Turning it off does **not** put already-awake bots to sleep
> (the hibernation hysteresis keeps any bot near an anchor awake), so run `/cavebot hibernateall`
> right after it. The harness does both with the scenario header `WAKEPROX: off` and restores `on`
> at the end of the run. Telemetry: `[WAKEPROX] switch on -> off`, a 60 s `[WAKEPROX] ... awake=
> cast= pinned= ambient= suppressed prox=(bots=) burst=(events=) roam= other= allowed forced= cascade=
> pinned= bed=` line while off, `[WAKEPROX] burst suppressed at (x,y,z)` per GM teleport, an
> `off-period` summary when it goes back on, and audit `wake result=suppressed`. `ambient` (awake bots
> that are neither cast-watched nor pinned) is the number a test-scope run wants near zero.
>
> **Auto-expiry (#261).** `off` is a lease, not a latch: a hard-killed harness runner never reaches
> its `wakeproximity on`, and production liveness used to stay dark until the next restart. Each
> `off` arms a window (default **120 min**; `off 30` = 30 min; 1-1440). A repeated `off` while off
> re-arms the window (and sets/clears `strict`) without resetting the off-period counters. When the
> window runs out, the engine logs `[WAKEPROX] AUTO-EXPIRY: the Nm off-lease ran out ...` (warn), the
> `off-period` summary and `switch off -> on by auto-expiry`. `status` and the 60 s line show
> `lease=<min>m expiresIn=<s>s`. The harness runner uses a 30-minute lease (header
> `WAKEPROX_MIN: N` overrides) and re-arms it before any step once the last arm is 5 minutes old, so a
> killed runner leaves the switch off for at most ~30 minutes.
>
> **Strict mode (#261): `wakeproximity off strict [<min>]`.** Plain `off` keeps party co-wake, so a
> camera on a bot in a 5-member party still wakes 5. Strict trades that realism for a hard awake count:
>
> | | plain `off` | `off strict` |
> |---|---|---|
> | rest of the woken bot's party (wakeBot leader cascade) | woken (`cascade`) | **not woken** (`strictCascade`, one `[WAKEPROX] strict: '<bot>' woke without its party #N` line per wake) |
> | an awake bot starting a NEW live party hunt from its reroll (force-wakes up to 4 recruits) | allowed | **skipped** (`strictParty`); the reroll falls through to travel. Hibernated bots still form virtual parties |
> | explicit `partyhunt`, `<bot> wake`, camera login by name, pins, bed timers | allowed | allowed |
>
> What a watched party bot does in strict mode: a **leader** wakes alone and carries on with its
> supports asleep in the pool (no Canary party is built for it; if the supports wake later, after the
> switch goes back on, the normal cascade builds it then). A **support** wakes alone, finds its
> leader hibernated and leaves the party hunt on its first tick (`doPartyHunt` -> `exitPartyHuntMode`,
> the same exit as a leader that logged out), then rerolls solo. So strict mode changes what a
> watched party bot does; use plain `off` when the party behaviour is what the test is about.
> `strict` is cleared whenever the switch goes back on.
>
> **Settle window after `on` (no pop-ins).** While the switch is off, suppressed bots keep moving in the
> virtual sim, so some drift onto a real player's screen. Normally a bot is woken 100 tiles out, long
> before it is in view; but on `on` every such bot used to wake at once where it stood, and a bot with
> no route to rewind (IDLE/DWELLING/TRAVELING; only HUNTING patrol/leaving and Adventurer Stone bots get
> the off-screen walk-in from `chooseWakePosition`) appeared on screen with the login sparkle. For
> **10 minutes** after the switch goes on, every bot that was suppressed during the off period is woken by
> the proximity loop only while it is off every anchor's screen (`botVisibleFrom` box + 2 tiles); an
> in-view offer is held and re-offered, so the bot stays as invisible as it already was until it walks out
> of view or the watcher moves. Forced, cascade, roam and teleport-burst wakes are not held. Telemetry:
> `[WAKEPROX] switch off -> on by <who>; settle: N bot(s) ...`, a 60 s `[WAKEPROX] settle 60s: held N
> in-view wake offer(s) from M bot(s); K still settling, window ends in Ss`, and `settle window over`.
> Do not run `hibernateall` or toggle the switch while a real player is online anyway: the switch is
> global, so `off` also stops the ambient wakes around that player for the whole off period.

> **What debug mode guarantees (#124).** After `reload debug,<names>`:
> * **Non-debug bots do not exist.** They are despawned (true offline), and while isolation is on the
>   engine refuses every path that would bring one back — `activateBot`, `wakeBot`, party
>   conscription — logging `[DEBUG_ISOLATE] refused <path> ...`. A 1 s engine sweep despawns any
>   that slip through anyway (`[DEBUG_ISOLATE] despawned ...`; expected to stay at zero). The
>   population scheduler is off.
> * **Pinned debug bots take no self-initiated actions**: no activity reroll (no hunts/POIs/travel),
>   no hibernation, no vigilante / random PK / PK re-engage, no gang raids (neither scouting one nor
>   being conscripted into one), no 60 s idle-fallback teleport to the temple.
> * **They still defend themselves.** A pinned bot that is attacked runs the normal self-defense
>   decision (fight / flee / ignore). Watching the AI react to an attack is a common reason to debug
>   a bot, and a bot that stands still while being killed would hide exactly that behaviour.
> * They do whatever the operator commands (`goto`, `hunt`, `pk`, ...).
> * A plain `/cavebot reload` while debug mode is active ENDS it: pins cleared, isolation off,
>   scheduler on (it is the escape hatch; start a new session with `reload debug,<names>`). Bots
>   despawned during the session stay offline until a server restart.
> * Isolation never runs without a pinned bot: `debugisolate on` is refused while nothing is
>   pinned, the sweep is a no-op then, and unpinning the last bot (`pin off` / `probe off`) turns
>   isolation off with a `[DEBUG_ISOLATE] OFF (the last pinned bot was unpinned ...)` warning.
>   Unpinning one of several pinned bots warns that the sweep will despawn it within 1 s.
>   `probe on` pins before it wakes, so it works under isolation.
> * Turning isolation off (command or last unpin) restarts the population scheduler only if
>   `debugisolate on` was what stopped it; otherwise the line says "scheduler still OFF".

> **`reload debug off` does not repopulate.** It clears the flag and re-activates whatever is still
> registered, but `BotStartup` — the globalevent that loads bots from the DB — only runs at server
> **start**. Leaving debug mode therefore leaves you with just the handful of bots that survived it
> (measured: 500 → 1). Plan a restart whenever you exit debug mode.

**Navigation diagnostics**

| Command | Purpose |
|---|---|
| `/cavebot zplan x,y,z x,y,z` | plan a route between two tiles without moving a bot — **z-hops only** |
| `/cavebot zplan x,y,z x,y,z -v` | same + per-leg `[ZLEGCOST]` trace in the journal |
| `/cavebot route x,y,z x,y,z` | the **complete tile-by-tile** route: every hop *and* every tile between them |
| `/cavebot route x,y,z` | same, from the first awake bot's position |
| `/cavebot route … wide` | trace with the **planner's** walker instead of the generic one (see below) |
| `/cavebot zgraph x,y,z` | portals near a tile, plus graph/blacklist totals |
| `/cavebot npcapproach <name>` | show the approach tiles derived for an NPC |
| `/cavebot tpscan x,y,z [r]` | read-only inspector for teleport / floor-change tiles |
| `/cavebot fishspots` | what the fishing-spot index actually holds |
| `/cavebot botcfg` | dump every navigation tunable **as actually loaded** from config.lua |
| `/cavebot cache` | per-cache hit rate and recompute cost |
| `/cavebot pathtest [N]` | compare the bot pathfinder against the engine's, N sample routes |
| `/cavebot pathbench [N]` | time server vs bot kernel vs kernel+jitter, µs per pathfinding call |
| `/cavebot dumpnav x1,y1,x2,y2,z1,z2` | dump a map region for the offline path simulator |
| `/cavebot dumpnav world [file]` | the whole map as a sparse v3 dump (no tile materialised; runs as a job) for `botnavsim poiroutes` |
| `/cavebot zparity [N]` / `zoracle [N]` / `zpass parity [z]` / `zstat census` / `zbench a b [N] [cold]` | z-planner self-checks. **Jobs**: they return at once, run 4 ms per bot tick, and report via `zjob` and the journal. `zparity` default 3, max 20 |
| `/cavebot resident status` / `resident list [island]` / `resident check` | residents of the starter islands: counters; everybody with rank, level, position and what it does; those outside of their area. See §11e |
| `/cavebot townpick` / `townpick on\|off` / `townpick x,y,z` | Town pick: status + 5-min counters; A/B switch (off = straight-line picks, back on at every engine load); the pick at a tile with the towns the reach table allows and their cached planner estimates (plans far temples synchronously, admin-style). See §3 "Which town a bot is in" |
| `/cavebot zjob` / `zjob cancel` | the running admin job's progress, or the last result; cancel it |
| `/cavebot roam` | ambient-roam inventory: live sessions, ledger, per-cluster counts, suppressed anchors |
| `/cavebot intown x,y,z` | why a tile counts as in-town (or not) — prints each rule's own verdict |
| `/cavebot roamanchor x,y,z` / `roamanchor off` | synthetic anchor, so roam is drivable with nobody logged in |
| `/cavebot wprank [hunt <id>\|route <town>\|reset\|dump]` | per-waypoint ranking: authored hunt / route rows by live stuck / skip / off-floor / teleport / FC / door failures against passes (see §6d); `dump` = CSV for the offline simulator |
| `/cavebot levelgate [x,y,z]` | rooms behind level doors (§14) |
| `/cavebot arrive [town id]` | where bots go after arriving by boat |
| `/cavebot splice <town id> [from to]` | short cuts in the routes of a town (§11c) |

**Hunts, parties, claims**

| Command | Purpose |
|---|---|
| `/cavebot partyinfo` | active bot-party info |
| `/cavebot partystop <name>` | dissolve one bot's party hunt |
| `/cavebot claims` / `listclaims` | active player spawn-claims |
| `/cavebot clearclaim <name>` | admin force-release a player spawn-claim |
| `/cavebot claim [name]` | claim a spawn. **Always** flags you as hunting, even when no spawn matches |
| `/cavebot release` / `unclaim` | release your claim **and** clear the hunting flag |
| `/cavebot simulate route\|hunt\|poi …` | dry-run a route/hunt/POI without a live bot |
| `/cavebot spawngroups` | hunts that share a spawn, and how many bots are there |
| `/cavebot danger list\|add\|clear\|check` | places where bots died and that they avoid |
| `/cavebot seasonhunt` | the Nightmare Isle hunts: which portal is open and who went in |
| `/cavebot invites` | party invitations that bots are answering |
| `/cavebot assemblies` | parties that are still gathering |
| `/cavebot party <vocations: ek,ed,ms,rp,em>\|leave` | bots join your party, or leave it |

**Data editing** (DB-backed waypoint/POI tables)

| Command | Purpose |
|---|---|
| `/cavebot routewp\|routeadd\|routedel …` | inspect / add / delete city-route waypoints |
| `/cavebot huntwp\|huntadd\|huntdel …` | inspect / add / delete hunt waypoints |
| `/cavebot hunttarget\|targetadd\|targetdel …` | inspect / add / delete hunt target monsters |
| `/cavebot poi\|poiadd\|poidel\|poiupdate …` | inspect / add / delete / update POIs |

> House claiming is **not** a `/cavebot` subcommand — it moved to the standalone `/house`
> talkaction (`data/scripts/talkactions/player/bot_house.lua`).

**Tests and measurements**

| Command | Purpose |
|---|---|
| `/cavebot runaway on\|off\|status\|reset` | following monsters that run away, and its counters (§6b1) |
| `/cavebot teamloot on\|off\|status\|reset` | every bot of a team hunt opens corpses, not only the leader (§5) |
| `/cavebot botyield on\|off\|status\|detour on\|off\|party on\|off` | bots stepping aside for each other |
| `/cavebot placeguard [status\|dawnport\|at <x,y,z> [level]\|rebuild]` | places bots may not be put on (§11b-1) |
| `/cavebot partypos status\|force <seconds>\|probe <bot>\|<x,y,z>` | finding a free place beside the leader (see Party placement above) |
| `/cavebot perfstat` | times of the bot loop |
| `/cavebot perfphases` | times of each part of the bot loop |
| `/cavebot perfreset` | starts a new measurement |
| `/cavebot probe list\|clear` | bots that count as watched |
| `/cavebot zkernel [adj\|ref]` | which planner is used |
| `/cavebot gangtest <victim>;<bot>[;<bot>...]` | bots attack someone together (§5) |
| `/cavebot pvpmark <attacker>;<target>` | as if the first had attacked the second |
| `/cavebot pvpclear <test character>` | removes its marks and skull |
| `/cavebot fleetest <attacker>;<bot>` | the second bot flees from the first (§5) |
| `/cavebot pvparena <x,y,z>;<number>` | finds open places for PvP tests |

### `zplan` vs `route`

`zplan` answers *"which floor transitions does the planner pick?"* — it prints hops and the
Chebyshev distance between them, nothing else. A route can look perfect in `zplan` and still be
unwalkable, because Chebyshev distance says nothing about whether a route exists.

`route` answers *"can the bot actually walk this, and by what path?"* It replays the real walker
leg by leg through the same pathfinder and the same node budget the live bot gets, and prints
every tile. It sees live doors, creatures and house flags, which the offline simulator cannot.

**Two walkers now exist, so the header line names which one was modelled:**

- default — `walker=generic goTo (chunked, 512 nodes, dist<=50)`. What ordinary bots use: a
  12-tile chunked search, re-pathed per chunk.
- `wide` — `walker=planner tier 2 (direct, 4096 nodes, dist<=200)`. What the scoped route planner
  issues: ONE direct search to the true destination, no chunking.

The default deliberately does **not** escalate to a wide search on a failed chunk. It used to,
mirroring an escalation `goTo()` no longer has — which made the diagnostic *over-report*
reachability, the exact diagnostic-vs-live divergence this command exists to eliminate. Use
`wide` explicitly to preview what the planner would find.

Read the per-leg annotations:

- `= N tiles OK` — the search carried the leg, the normal case.
- `*** NO PATH *** (stuck at (x,y,z) aiming for (x,y,z) [cheb=N])` plus `reached N tiles before
  stalling` — unreachable for this walker. A leg that walks 30 tiles then stops is a different bug
  from one that cannot take a single step; the annotation distinguishes them.
- `cheb=N > CHUNK_DIST=12 -> goTo() would aim at (x,y,z) which is REACHABLE/ALSO UNREACHABLE` —
  on a failed leg, prices the straight-line chunk target. This is what separates "the target is
  truly unreachable" from "chunking aimed into an obstacle and gave up on a route that exists".
  Suppressed in `wide` mode, which has no chunk target.

A large `route` sweep is not free — it briefly raises tick times. That is the diagnostic's own
cost, not steady-state load.

### Per-bot — `/cavebot <name> <subcommand>`

Quote names containing spaces: `/cavebot "Aldric Abunce" status`.

**State & lifecycle**

| Command | Purpose |
|---|---|
| `/cavebot <name> status` | full state report (state, pos, hp/mana, hunt, fc, travel) |
| `/cavebot <name> pos` | short position report |
| `/cavebot <name> info` | detailed state info |
| `/cavebot <name> routeinfo` | read-only dump of the bot's live navigation state |
| `/cavebot <name> why [hunt\|poi\|reroll]` | #40 the planner's last decisions (ring of 6, newest first, hibernated bots too): the roll and its outcome, every hunt/POI candidate refusal counted by reason with up to 8 named examples, the pick, and the inferred outcome (`ended`/`aborted <phase> <min>m k=<kills> <reason>`, or `in progress`) |
| `/cavebot <name> stop` | halt everything — also grants a 5-min no-reroll cooldown |
| `/cavebot <name> resume` | resume normal AI from IDLE (cancels `stop`) |
| `/cavebot <name> wake` | wake a hibernated bot — **required before any other per-bot command** |
| `/cavebot <name> hibernate` | force hibernation — the only path that hibernates a **pinned** bot (it stays pinned) |
| `/cavebot <name> active [x,y,z]` | force-activate an inactive bot (at a tile, or at its temple) |
| `/cavebot <name> inactive` | force-deactivate (true offline — removed from the world) |
| `/cavebot <name> pin on\|off\|status` | hold a bot for a test: no self-assigned hunts/POIs, no hibernation, no scheduler logout; a hunt you give it keeps its script across resupply (no expiry; see *Pin and teleport semantics* below) |
| `/cavebot <name> roam status` | this bot's roam session — phase, leg, destination, home, fail streak |
| `/cavebot <name> roam end` | end its roam session (releases it back to normal AI) |
| `/cavebot <name> roamregion` | the reachable region roam would use from this bot's nearest anchor |
| `/cavebot <name> gear [refresh]` | what it wears; refresh equips it again |
| `/cavebot <name> loot` | the corpse it is at |
| `/cavebot <name> storages` | its quest storages |
| `/cavebot <name> monk` | harmony, serene and virtue of a monk (§5x) |
| `/cavebot <name> fishinfo` | its fishing trip |
| `/cavebot <name> seen` | creatures its cast should show |
| `/cavebot <name> houseinfo [house id\|near]` | what the house it is in, or another one, has inside (§10) |
| `/cavebot <name> houseexit [house id]` | how it gets out of the house (§10) |

**Movement**

| Command | Purpose |
|---|---|
| `/cavebot <name> goto x,y,z` | walk the bot to a tile (uses the full nav stack) |
| `/cavebot <name> teleport x,y,z [keephunt]` | place the bot on a tile instantly; ends its hunt/travel in place and holds an unpinned bot 5 min like `stop` (`keephunt` = hunt continues, may jump back to its patrol start) |
| `/cavebot <name> navigate <poi>` | walk to a POI in the current city |
| `/cavebot <name> sequence <poi1,poi2,…>` | multi-leg navigation |
| `/cavebot <name> travel <city> [wp#]` | inter-city travel, or teleport to a route waypoint |
| `/cavebot <name> stairs up\|down` | force a floor change |
| `/cavebot <name> step <dir>` | force a single step |
| `/cavebot <name> poi` | detect the nearest POI |
| `/cavebot <name> routes` | list available travel destinations |

> **Before a manual `goto`, run `stop` first.** The planner branch is gated on
> `!followingCityRoute`, so a bot mid-city-route silently never reaches it, and the autonomous
> reroll will otherwise steal the bot mid-walk. `stop` clears both.

**Hunting & parties**

| Command | Purpose |
|---|---|
| `/cavebot <name> hunt [name\|id]` | start a hunt (named/id, or auto-pick) |
| `/cavebot <name> endhunt` | force hunt-time expiry so PATROLLING moves to LEAVING |
| `/cavebot <name> endhunt now` | enter LEAVING this tick from wherever the bot stands; a bot already in LEAVING or RESUPPLYING is left alone (#413: it used to reset the leg to wp 1 and abort `ROUTE_TOOFAR`). `[CMD_ENDHUNT] ... now kept` / `now from phase=` |
| `/cavebot <name> debug_kills <N>` | per-bot hunt kill limit (0 = time-based only) |
| `/cavebot <name> partyhunt [scriptId]` | force an EK bot to start a party hunt |
| `/cavebot <name> advstone [chest\|dummy [wepId]\|wp]` | manually start an Adventurer's Stone trip |
| `/cavebot <name> disbandparty` | ends its party |
| `/cavebot <name> invitebot <bot name>` | invites another bot into its party |
| `/cavebot <name> lure [number\|off]` | how many monsters it gathers before it fights (§6a) |

**Forced behaviours** (skip the random roll + pacing gates, so a behaviour can be exercised on
demand — everything that would make the action *illegal* still applies, and the reason comes back
in the reply rather than failing silently)

| Command | Purpose |
|---|---|
| `/cavebot <name> house [house id]` | visits a house |
| `/cavebot <name> bed [house id]\|status\|wake\|timer <seconds>` | sleeps in a bed (§10) |
| `/cavebot <name> shrine [reward\|imbuing]` | visits a shrine |
| `/cavebot <name> event join cake\|halloween\|full_moon\|stampede\|fury_gates\|lightbearer\|grynch\|santa\|winterlight \| leave \| status` | goes to a seasonal event |
| `/cavebot <name> spar <bot name>\|stop` | practises fighting with another bot (§5) |
| `/cavebot <name> eat` | force one food-eating attempt |
| `/cavebot <name> potion [health]` | force a potion drink (defaults to mana) |
| `/cavebot <name> rune` | force one rune conjure |
| `/cavebot <name> support` | force one ambient support cast (still refuses while hunting — by design) |
| `/cavebot <name> supportlist` | the whole support-spell pool and why each entry is/isn't castable now |
| `/cavebot <name> fish` | force a fishing trip |
| `/cavebot <name> fishice [waypoint]` | ice-fish beside the bot, or at the nearest `fish:` waypoint (alias: `icefish`) |
| `/cavebot <name> idleclock` | report the idle clock the **unforced** rune gate reads (needs 10s idle or fishing) |

**Inspection & world editing**

| Command | Purpose |
|---|---|
| `/cavebot <name> scan [radius]` | scan for floor-change tiles |
| `/cavebot <name> scandoors [radius]` | scan nearby tiles for closed doors |
| `/cavebot <name> tileinfo x,y,z` | dump a tile's items and flags; each item also shows ` aid=` / ` uid=` when set and ` movable` (#377: the aid / uid decides which script answers a use) |
| `/cavebot <name> use x,y,z` | use the item at a position (sewer/ladder interaction tests) |
| `/cavebot <name> placeitem <id> <x,y,z>` | place an item for testing |
| `/cavebot <name> removeitem <id> <x,y,z>` | remove an item for testing |
| `/cavebot <name> pk <target>` | force a PK attack |

**Logging & debug stream**

| Command | Purpose |
|---|---|
| `/cavebot <name> verbose on\|off` | per-bot castLog stream to the journal (alias: `log on\|off`) |
| `/cavebot <name> debug on\|off\|status` | per-bot debug stream |
| `/cavebot <name> debug grid on\|off` | ASCII surroundings grid |
| `/cavebot <name> debug events on\|off` | `[BOT:EVT]` event log |
| `/cavebot <name> debug snapshot <ms>` | snapshot interval |
| `/cavebot <name> log on\|off` | the same as verbose |
| `/cavebot <name> roamcast on\|off\|status` | messages about its stroll in the cast |

> `verbose on` is usually the right tool, **not** `reload debug,<name>`: it puts one bot's
> `PLAN:`/`PLEG:`/`ZLEG:`/`IDLE-NAV:`/`FC_VERIFY:` lines into the journal without despawning the
> other 499 or requiring a restart to undo.

**Tests with one bot**

| Command | Purpose |
|---|---|
| `/cavebot <name> probe on\|off\|status\|watch on\|off\|teleport <x,y,z>` | counts as watched by a player |
| `/cavebot <name> huntabort <hunt id> [times]` | starts a hunt and breaks it off |
| `/cavebot <name> huntpatrol <hunt id>` | starts a hunt at its first waypoint |
| `/cavebot <name> partytest <vocations> [min,max] [teleport]` | gathers a party as if it were a player |
| `/cavebot <name> rescue` | is brought to the temple |
| `/cavebot <name> mwall <x,y,z>` | throws a magic wall |
| `/cavebot <name> monkdrill <drill>` | practises monk spells |
| `/cavebot <name> setlevel <level>` | changes its level |
| `/cavebot <name> aipause on\|off` | freezes it |
| `/cavebot <name> testhp <hitpoints>` | sets its health |
| `/cavebot <name> testmonster <monster>[;<health %>[;<x,y,z>]]` | puts a monster beside it |
| `/cavebot <name> testdie` | dies |
| `/cavebot <name> efficiency <percent>\|off` | how many of its turns it uses in fights; a test number for this bot only, until the restart (§11g) |
| `/cavebot <name> pvphand dove\|white\|yellow\|red [secure\|open]` | its PvP mode, while aipause is on (§5y) |
| `/cavebot <name> pvpskull none\|white\|red\|black` | gives it a skull |
| `/cavebot <name> pvpstep n\|e\|s\|w` | takes one step by the PvP rules |
| `/cavebot <name> pvpclear` | removes its marks and skull |
| `/cavebot <name> pvpstate` | its PvP mode, skull and target |
| `/cavebot <name> pvpwar` | loads the wars of its guild again |
| `/cavebot <name> pvpfrags [reset]` | its unjustified kills |
| `/cavebot <name> pvpparty <player>` | joins the party of this player |
| `/cavebot <name> pvpvigilante <player>` | goes after this player as if after a player killer |

#### Pin and teleport semantics

> **`pin on`** (the bot must be awake) promises *no auto tasks, no hibernation* and the engine enforces
> both on every path:
> * `hibernateBot` refuses a pinned bot on the Lua 30 s hysteresis, `hibernateall` (which skips pinned
>   bots up front and replies `skipped N pinned`), roam release, and the population scheduler never
>   logs one out. A party-hunt leader with a pinned support stays awake too (no team split).
>   Journal: `[PIN] hibernate skipped bot='X' guid= path=lua|roam|leader-of-pinned refusals=N total=M`,
>   at most once a minute per bot; `pin status` adds `hibSkips=` / `hibSkipsTotal=`.
>   The Lua hysteresis reads the pin (`pin status`) and stops asking a pinned bot (#334); #448: a refused ask
>   re-reads it at once (at most once per bot per 10 s, the #440 gate), so a fresh pin costs about one
>   refusal instead of ~300 a minute until the 120 s re-read. Journal: `[BotHibernation] pin guid= name=
>   pinned=true learned=refusal`, `pinLearned=` on the 60-tick `[BotHibernation]` line.
> * **Explicit by-name hibernate still works**: `/cavebot <bot> hibernate` puts a pinned bot to sleep and
>   it stays pinned (it never wakes by itself; `<bot> wake` brings it back pinned). A bed sleep the
>   operator sent it to (`bed`/`house`) also completes. Decided for #276: only a command that names the
>   bot overrides a pin; mass operations (`hibernateall`) never do.
> * **The hunt script survives resupply.** A pinned bot you give a hunt does not re-roll at the depot
>   (`botResupplyRehuntPct` is not consulted): it finishes the shop leg and heads back out on the same
>   script with a fresh hunt clock (`[PIN] resupply kept hunt bot= script= site=live|virtual`). If the
>   script vanished (reload) the hunt ends and the bot idles; it never picks a new one by itself.
> * `pin off` returns the bot to normal AI, hibernation included (`[PIN] off ... hibSkips=N`).
>
> **`teleport x,y,z`** takes the bot over, like `goto`/`stop`/`pin on` (#211, #238). A HUNTING or
> TRAVELING bot used to be pulled straight back by its hunt (TRAVEL_TO/PATROLLING teleport-to-patrol-
> start, >30 tiles). Now the hunt (or travel) ends **in place**: reservation released, a party hunt it
> led dissolved, its fight dropped, no temple jump (`[CMD_HUNT_END] bot= via=teleport script= state=
> phase=`). An unpinned bot is then held 5 min like `stop` so it does not re-roll into a new hunt and
> teleport away (`resume` releases it early; `goto` still works during the hold); a pinned bot is held
> by its pin. `teleport x,y,z keephunt` keeps the old behaviour for moving a hunter within its hunt.
>
> **Adventurer's Stone trips (#377).** A trip owns the whole tick (`processBot` returns after
> `doAdventurerStone`), so every operator take-over ends it first: `pin on`, `teleport` (with or without
> `keephunt`), `goto`, `stop` and `probe teleport` (all through `commandResetWalk`), and the `huntpatrol`
> test driver. Journal: `[ADVSTONE] exit reason=operator bot= virtual=0 town= pos= via=command|huntpatrol`.
> The trip ends where the bot stands; `pin off` then sends a bot still standing on the island home to its DB
> home town's temple, like the restart orphan rule (`[ADVSTONE] exit reason=unpin_orphan`). The
> `[ADVSTONE] restart resumed= orphan=` totals line of `restoreAllStates` now prints on every boot, also
> when no persisted row is left (activation applies most rows itself).

#### Isolating one bot to observe it

```
/cavebot reload debug,Aldric Abunce     -- only this bot runs; the rest stay hibernated, no tasks
/cavebot Aldric Abunce pin on           -- stop it self-assigning work over your test
/cavebot Aldric Abunce verbose on
/cavebot Aldric Abunce teleport 32345,32265,5
/cavebot Aldric Abunce goto 32350,32225,5
```

#### Running commands headless (no game client)

Every command above can be queued through the `bot_commands` MySQL table. The manager drains it on
a 10s interval and writes the reply back into the row's `result` column (and to the journal):

```sql
INSERT INTO bot_commands (bot_name, command) VALUES ('Aldric Abunce', 'status');
INSERT INTO bot_commands (bot_name, command) VALUES ('_global', 'botcfg');
INSERT INTO bot_commands (bot_name, command) VALUES ('_global', 'reload');
```

Use `_global` as the bot name for the global subcommands. Poll `processed = 1` to know a row is
done — `result` is an empty string, **not** NULL, while pending, so `COALESCE(result,'')` is not a
usable completion test.

> **This path bypasses the talkaction's Lua allowlist**, which the in-game `/cavebot` goes through.
> A global subcommand can therefore work perfectly here while being unreachable in game — exactly
> how `/cavebot route` shipped broken. When adding a subcommand to the engine, also add it
> to `data/scripts/lib/cavebot_commands.lua` (the help and the allowlist in one),
> and verify it **in game**, not only through the queue.

#### Driving a bot from Cast Chat (cast operator)

`/cavebot` also works typed into the **Cast Chat** channel while you spectate a bot, but it needs a
password — `@cast` login is otherwise unauthenticated, so anyone watching would inherit bot control.

1. Set `castOperatorPassword` in `config.lua` (requires `authType = "password"`, which is the
   default; the secret rides the login password field). Restart — it is a core-binary config key.
   **The web login must forward it.** Protocol 13+/OTClient logs in through MyAAC's `login.php`,
   not the game server's port 7171, and that endpoint builds the session key itself. It has to
   emit `"@cast\n" . ($request->password ?? "")` — an empty tail silently disables operator mode
   for every viewer with no error anywhere. Source of truth is `deployment/web/login.php`; copy it
   to `/var/www/html/login.php` (the live web root is not a git repo, so this edit is otherwise
   unversioned). The legacy 7171 path already does this at `protocollogin.cpp:43`.
2. Log in with account **`@cast`** (or `@livestream`), that password, and the **bot's name** as the
   character.
3. You get *"Operator session: type /cavebot &lt;command&gt; here…"* in Cast Chat. Now type normally:

```
/cavebot "Keira Elsoutchawnc" wake
/cavebot "Keira Elsoutchawnc" travel thais
```

What to expect:
- **Only `/cavebot` is dispatched**, and only when the character you are watching is a bot.
  Any other `/command` is forwarded as ordinary chat, exactly as before.
- **The watched bot is the acting player.** `/cavebot routeadd|poiadd` with no coordinates records
  the tile *the bot you are watching* is standing on — usually what you want. By the same token
  `/cavebot simulate …` walks that bot through the waypoint list.
- **Output is visible to every viewer** of that bot, not just you (`Player::sendTextMessage` fans
  out to all cast viewers).
- A wrong password silently leaves you an ordinary read-only viewer. Five failures from one IP
  within 5 minutes locks operator elevation from that IP for 15 minutes.
- Every command is audited to the journal as `[Cast][OP]`.

A *human* broadcasting their own character still cannot use Cast Chat commands — `parseSay`
short-circuits caster `CHANNEL_CAST` text before it reaches the talkaction dispatcher. That is a
separate gap and is not covered here.

Two things that bite:
- **A hibernated bot rejects every command** with *"Use '/cavebot &lt;name&gt; wake' first."* After a plain
  `/cavebot reload` with no players online, most bots hibernate within seconds.
- **`/cavebot reload` can crash the server** (known, unfixed): walk tasks scheduled from inside the
  `.so` can fire after `dlclose` has unmapped their code — `botStartAutoWalk`'s lambda in
  `Dispatcher::executeScheduledEvents`, SIGSEGV. It is a race, so it succeeds most of the time and
  is likeliest when bots are actively walking. `systemctl restart canary` has no such race; prefer
  it when the timing matters.

### Player-facing
| Command | Purpose |
|---|---|
| `/cavebot claim [name]` | reserve the hunt spawn you're standing in (kicks the bot hunting it, ~1h). **Also flags you as hunting even if no spawn matches** — while flagged and outside a town, ambient bots stay away and the hunt selector stops steering bots toward you |
| *(trade window)* | right-click an awake bot -> Trade: offer coins to buy from its backpack, or items to sell; it names its price and accepts after you do (§8a) |
| `/cavebot release` | release the spawn **and** clear the hunting flag |
| `/party <vocs> [min,max] [teleport]` | summon bots into your party. Uncapped size; `[100,1500]` sets an explicit level range; `teleport` forces the old instant assembly instead of walking them in |
| `/party leave` | dismiss your party bots (each rolls its next activity from where it stands) |
| `/botguild invite <bot>` | guild leader/vice: invite a bot player into your guild (#452; it accepts or declines by the §5c rules and PMs you; `!botguild` too; PM verb `ginvite` still works) |
| `/botguild kick <bot>` | guild leader/vice: remove a bot from your guild (PM verb `gkick` still works) |
| `/botguild list` | the bots in your guild |
| *(click-invite)* | inviting a bot from the game client works too — it accepts after 1.5-4.5s unless it is in a bot party hunt or mid-fight |
| `/cast on` / `/cast off` | start / stop broadcasting your character |
| `/house "<name>" owner` | claim a free bot house (no house + can pay rent) |
| `/house "<name>" sub-owner` | become sub-owner of a bot house |
| `/house "<name>" release` | release a house you claimed (bot reclaims it) |

### Bot command verbs (PM, party chat, control panel) — #91
Players command bots the way playerbots users do: **PM a bot**, or type in the **party channel**, or
click the **OTClient panel**. One engine layer (`bot_verb.cpp`) serves all three.

`[#w|#p|#g] [@address[,address]] verb [args]` — e.g. `@ek stay`, `@ed heal me`, `@100-300 follow`,
`@Sir_Bob invite`, `#p who`. In the party channel a message whose first word is not a verb is ordinary
chat; with no `@address` every bot in your party answers.

| Address | Matches |
|---|---|
| `@all` | everyone (the default) |
| `@ek` `@knight` `@tank` / `@ed` `@druid` `@heal` / `@ms` `@sorc` / `@rp` `@paladin` / `@dps` | by vocation (dps = ms + rp) |
| `@100-200`, `@500+`, `@250` | by level band |
| `@Name`, `@First_Last`, `@Fir` | by name (`_` = space; first name or a 3+ letter prefix) |

Replies go back where the command came from (PM → whisper, party → party channel, panel → panel);
`#w` / `#p` / `#g` override (guild falls back to whisper if the bot is not in your guild).

**Security ladder** — every refusal says why:

| Rung | Who | Verbs |
|---|---|---|
| stranger | anyone | `help` `who` `stats` `lfg` `wts` `invite`/`join` `leave` `summon <ek,ed..> [min,max] [teleport]`; `ginvite` `gkick` (also a leader/vice-leader of a player guild; = `/botguild invite\|kick`, §5c) |
| party | a member of the bot's party | `follow` `stay` `attack [name\|my target]` `flee` `come` `heal [me\|name]` `hunt` `loot` `status` |
| leader | the human who leads the bot's party | `kick` |
| gm | gamemaster account or access group | `cmd <any /cavebot subcommand>` |

A red/black-skulled player is refused everything ("I don't deal with murderers"). Rate limit: 6
commands per 10 s per player, then one "slow down".

What the orders do (human-led party members only; erased when the bot leaves the party):
`stay` holds the tile and fights only what it can reach from it; `follow` clears every order;
`flee` (20 s) / `come` (8 s) drop the target and stick to the leader; `attack` forces a target
(without a name: your current target; players only if you are fighting them); `hunt` attacks any
monster within 6 tiles of the leader when the leader has no target; `heal` (druids) casts exura sio
now and keeps you first in line for 30 s; `loot` is refused by design (bots never loot while a human
is in their party); `invite` sends you a real party invite the bot then accepts; `summon` is
`/party`.

Journal: `[BOT_VERB] from=… src=pm|party|opcode verb=… target=… level=… need=… result=… reply=…`
for every verb, and `[BOT_VERB] apply bot=… mode=… tgt=… leaderDist=…` (≤ 1 per 5 s per bot) when an
order changes what a bot does.

### OTClient control panel (`otclient/modules/game_botcontrol`) — #26 / #94
A floating **Bot Control** window (top-menu bot icon, or `Ctrl+Shift+B`): the bots in your party and
the bots on your screen with level, HP/MP, AI state and current order; buttons Follow, Stay, Attack
(my target), Flee, Heal me, Hunt, Invite, Kick, Summon; a reply line. "Only the selected bot" sends
the order to the selected row instead of `@all`.

**Install** (OTClient 4.2 / OTClient Redemption): copy the folder `otclient/modules/game_botcontrol`
into the client's `mods/` directory (so `mods/game_botcontrol/game_botcontrol.otmod` exists) and
restart the client. It autoloads; nothing else to configure.

**Protocol** — ExtendedOpcode **120** (`data/scripts/creaturescripts/bot/bot_control_opcode.lua`).
Client → server is plain text: `list`, or `cmd <verb text>` (exactly what you would type in party
chat). Server → client is JSON: `{"t":"list","me","inParty","leader","bots":[{name,guid,cid,voc,
level,hp,mp,state,order,target,party,dist}]}` and `{"t":"res","verb","ok","text","replies":[{bot,ok,
msg,result}]}`. The server enables extended opcodes at login for every OTClient
(`ProtocolGame::sendClientLoginPreamble`), so the stock Tibia client never reaches this handler; the
security ladder is enforced server-side, never by the panel.

---

## 13. Configuration (`config.lua`)

All `bot*` keys live in `config.lua` and are read at script load. **Changing a
value** is hot: `/cavebot _global reloadconfig` re-reads the file with no rebuild
and no restart. **Adding or renaming** a key needs a rebuild.

### The decision weights — what a bot does next

Everything deciding **what a bot does next** is three percentage tables in the
`BOT ACTIVITY PERCENTAGES` block of `config.lua`. **Tables A and B must each sum
to 100.** If one does not, the server still boots and uses the numbers exactly as
written, but logs an error and stamps `TABLE A/B INVALID` on `/cavebot botcfg`
and on the 5-minute reroll summary. Nothing is silently rescaled.

**TABLE A — which activity to start.** Sampled every `botActivityRerollCooldownSec`
(30s) while a bot is idle. This cooldown is the single biggest lever in the block:
it scales every activity's absolute rate at once.

| Key | Default | Activity |
|---|---|---|
| `botActivityDwell` | 12 | stand around / micro-idle |
| `botActivityPoi` | 30 | walk to a point of interest (→ TABLE B) |
| `botActivityHunt` | 10 | take a hunt script |
| `botActivityParty` | 2 | form or join a party hunt |
| `botActivityTravel` | 46 | travel to another city |

`botActivityParty` is deliberately tiny: parties run 2-3 hours and occupy
`botPartyMaxPct` of the population, so a bigger number here creates *refused
attempts*, not more parties. Raise `botPartyMaxPct` instead. A bin whose attempt
fails takes a short `botActivityFallbackDwell{Min,Max}Sec` dwell rather than
donating its share to a neighbour.

**Idle-stuck safety net (#480).** An IDLE bot that has gone 15 minutes without a reroll is forced to
reroll (`checkIdleStuck`, live `doIdle` and the virtual `virtualAdvanceIdle` alike): every blocker
that is set is named and cleared (walk, city route + key, depot walk/locker wait, dwell walk, return
walk, house/shrine/fishing run, walk queue, reroll cooldown) and the roll runs. Exempt: debug pin,
`stop`, party assembly, an ambient roam session, a real PZ lock. Journal:
`[IDLE_STUCK] bot= guid= idleSec= hib= streak= pos= town= why=<flags> -> action=reroll result=<state>`.
Separately, `doActivityReroll` clears an orphan city-route key (`pendingNavDest` with no walk and no
route -- nothing would ever consume it, and it alone kept the busy guard shut):
`[REROLL_ORPHAN] bot= dest= state= hib= -> cleared`. Both are counted on the 5-minute
`IDLE_SUMMARY` line (`pendingNoWalk= idleStuckTotal= orphanNavTotal=`). **Acceptance: 0
`[IDLE_STUCK]` lines in a 6 h window**; each `[REROLL_ORPHAN]` is self-healed but names a leak site.

**TABLE B — which POI, once TABLE A picks POI.** Rolled over what the bot's
**current town actually has**, so these are shares of the available candidates,
not guaranteed rates. A *hibernated* bot cannot reach `npc`/`water`/`house`/
`shrine` (awake-only), so its roll covers the other seven rows renormalized.

| Key | Default | Key | Default |
|---|---|---|---|
| `botPoiDepot` | 19 | `botPoiWater` (fishing) | 14 |
| `botPoiDepotOutside` | 9 | `botPoiHouse` (→ TABLE C) | 13 |
| `botPoiTemple` | 5 | `botPoiAdvStone` | 6 |
| `botPoiBoat` | 8 | `botPoiRewardShrine` | 4 |
| `botPoiShop` | 5 | `botPoiImbuingShrine` | 4 |
| `botPoiNpc` | 13 | | |

**TABLE C — what to do once inside a house.** `botPoiHouse` only gets the bot
through the door. Rolled over what that *house* actually has — most have no
dummy and no hireling — so idle's realised share runs well above its number.

| Key | Default | Sub-activity |
|---|---|---|
| `botHouseIdle` | 26 | sit/stand around |
| `botHouseHireling` | 20 | interact with a hireling |
| `botHouseDummy` | 20 | train on a dummy |
| `botHouseLocker` | 19 | use the depot locker |
| `botHouseShrine` | 15 | use a house shrine (~19% of bot houses have one) |

Run **`/cavebot activity`** to see nominal, eligible-now and realised shares side
by side, split by awake vs hibernated — that is the authoritative view, and it is
why no derived "effective share" arithmetic is written into these tables.

### Other groups

- **Population:** `botPlayersOnline`, `botRookstayersPct` (§11e), `botPlayersShowAsOnline`
- **Liveness / density:** `botDensityCapEnabled`, `botDensityAnchorClusterRadius`,
  `botDensityCap{Inner,Mid,Outer}Radius`, `botDensityCap{Inner,Mid,Outer}LimitPct`
- **Ambient roam:** `botRoamEnable`, `botRoamReserveSlots`, `botRoamTargetPerCluster`,
  `botRoamMaxTotal`, `botRoamRadius`, `botRoamDwell{Min,Max}Ms`,
  `botRoamSessionMaxMs`, `botRoamReleaseTiles` — see §11b
- **POI crowding:** `botPoiCrowdCapCount`, `botPoiCrowdCapRadius`
- **Dwell:** `botDwellReroll{Min,Max}Sec`, `botDwellPoi{Min,Max}Sec`,
  `botDwellNpc{Min,Max}Sec`, `botDwellPostTravelSec`
- **Adventurer's Stone:** `botAdvStoneDwell{Idle,Chest,Dummy}{Min,Max}Sec`,
  `botAdvStoneChestDummyCapPct`
- **Motion / "alive":** `botWalkPause{ChancePct,MinMs,MaxMs,MaxPerRoute}`,
  `botWalkPauseObserved{ChancePct,MinMs,MaxMs,MaxPerRoute}`,
  `botTurnInPlace{ChancePct,IntervalTicks}`, `botMountChancePct`,
  `botPzRoam{Enable,IntervalMinSec,IntervalMaxSec,StayPct}`
- **Fidget drops:** `botFidgetChancePct`, `botFidgetInterval{Min,Max}Sec`,
  `botFidgetMaxItemValueGp`
- **Chat:** `botChatCooldown{Min,Max}Ms`, `botChatMasterChancePct`,
  `botChatAntiRepeatRingSize`, `botAdvertisingInterval{Min,Max}Ms`,
  `botWorldChatInterval{Min,Max}Ms`, `botHibernatedChatEnabled`, `botChatVerboseLog`
- **Gang raids:** `botGangEnable`, `botGangRequireObserver`, `botGangTargetPlayers`,
  `botGangMinSize`, `botGangMaxSize`, `botGangRecruitRadius`, `botGangVictimBand`,
  `botGangStageWindowMs`, `botGangScanCooldownMs`, `botGangVictimCooldownSec`,
  `botGangOddsVsPlayer`, `botGangOddsVsBot`, `botGangWallChancePct`,
  `botGangParalyzeChancePct`
- **Personality:** `botPersonalityRerollOnRestart`
- **Navigation realism:** `botNavJitterMask` (0-7), `botLaneEnable`, `botLaneRecoveryWps`,
  `botRoutePhaseDesync`, `botNavGraphTowns` (`""` = off / `"all"` / csv of town ids),
  `botJunctionSwitchPct`
- **Human jitter:** `botJitterDwellPct`, `botJitterDwellMin/MaxMs`, `botJitterUturnPct`,
  `botJitterRerollPct`, `botJitterWindowPct`
- **Load protection:** `botAwakeBudgetEnable`, `botAwakePathfindPerTick{Mid,High}`,
  `botAwakeRotatePct`, `botAwakeRotateWindowSec` — under dispatcher load, caps how many
  *unobserved* awake bots run their AI per tick. Bots a player can actually see are **never**
  throttled.
- **Simulated votes:** `botVotesEnable`, `botVotes{Oramond,Colours,Bewitched,Lullaby,Vintage,Anniversary}Chance` (percent
  per minute, decimals allowed, 0 = off), `botVotesOramond{Topics,Shortcut,Dungeon,Boss,Raid}`, `botVotesColoursWizards`
  (shares, `"name=number,..."`) — see §11d
- **Boss raids:** `botRaidEnable`, `botWarzoneTime`, `botWarzone{Min,Max}Bots`, `botWarzoneMinLevel`, `botWarzoneTankMinLevel`, `botDeepWarzoneTime`, `botDeepWarzoneMinLevel`, `botDeepWarzoneTankMinLevel` — see §11f
- **Efficiency:** `botHuntEfficiencyPct`, `botTeamHuntEfficiencyPct`, `botTeamHuntWithPlayerEfficiencyPct`, `botPvpEfficiencyPct`,
  `botEventEfficiencyPct`, `botWarzoneEfficiencyPct`, `botDeepWarzoneEfficiencyPct` (all 100 by default) — see §11g
- **Telemetry:** `botTelemetryEnabled` (default **off** — see §14)

> All bot configuration lives in `config.lua`. There is deliberately no second config file or
> override layer — changing a tunable needs a server restart, and that is the accepted trade for a
> single source of truth.

> **Non-bot server key:** `forceLogoutOnConnectionLoss` (default `false`) also lives in `config.lua`
> but is **not** a `bot*` key — it is read in C++, applies to **all** players, and needs a full
> rebuild + restart (it is **not** hot-reloadable via `/cavebot reload`). It force-kicks a character
> the instant its connection dies, bypassing the anti-combat-log block. See §5.

See `config.lua.dist` for inline comments and defaults on every key.

---

## 14. Debug & telemetry

- **Log level (`playerbotsLogLevel`):** the bots have a level of their own: `trace`, `debug`, `info` (default), `warning`,
  `error`, `off`. It works in every build and does not touch `logLevel`, whose `debug` only exists in debug builds.
  - `info`: a few lines per start (loaded, restored, saved, reloaded) and one `States:` line every 5 minutes.
  - `debug`: everything a single bot does, all counters and all timing. **Nearly every `[TAG]` this document names is a
    debug line.** Set it for development, or when looking into a problem.
  - Change it while the server runs: `/reload config` after editing `config.lua`, `log bots debug` in the server console,
    `/cavebot _global loglevel debug` in the game or through `bot_commands`. Without a value it tells the level.
  - Slow ticks and queries (`[DISP_SLOW]`, `[CYCLE_SLOW]`, `[DB_SYNC_SLOW]`, ...) are debug lines below 250 ms. From 250 ms
    on they are warnings, but only between "All N bots loaded" and the shutdown.
  - In code: `botlog::debug|info|warn|error|slow` (`src/lib/logging/bot_log.hpp`), `BotLog.*` in Lua. One bot or one tick is
    `debug`; the whole bot system, a few times per start, is `info`; something the server owner can fix is `warn`.
- **How busy the server is, and what a player feels of it:** once a minute, both debug lines:
  - `[DISP_BUSY] window= busy=<%> passes= longest=` (`dispatcher.cpp`): the share of the time the game thread worked instead
    of waiting. It agrees with Windows' own count for that thread (27.4 % against 27.9 %). `longest` is the longest pass.
    Normal play with 500 bots is 4-5 %. Above 35 % for ten minutes the fixes for crowded servers become worth it.
  - `[STEP_LAT] window= steps= p50= p95= max=` (`step_latency.hpp`): how late the steps of REAL players are answered. A step is
    due when its packet arrived, or when the character may move again if that is later; it is answered when the move is
    written to the connection. No line without steps. Pushes, teleports, refused steps and the rest of a map click after
    stairs don't count.
- **The script memory clean-up runs in slices:** a full Lua collection every 10 minutes stopped the server for
  0.12-0.29 s, the longest regular pause there was. `LuaEnvironment::checkGarbage` now looks at the heap every second and starts a
  cycle once the scripts have made 4 MB of garbage. The cycle runs in slices of 2 ms, 50 ms apart (`lua_garbage_cycle.hpp`).
  `[LUA_GC] window= cycles= slices= total= longest= longest_step= heap=` sums up each minute. `longest_step` is one piece LuaJIT
  cannot split; it grows with the garbage since the last cycle, hence the 4 MB: 7-9 ms with 200 awake bots, against 27-49 ms
  after 40 MB.
  Acceptance: `longest` <= 12 ms after the first two minutes, no `[DISP_SLOW] ... Calling GC`, and `heap` flat over the hours.
- **What a slow bot step did:** `[PROCBOT_SLOW]` ends with `state=` and `top=<cost bucket>:<ms>`. `[POI_PICK_SLOW] bot= pos=
  total= static= depot= boat= npc= fish= house= shrine=` splits a destination pick of 10 ms or more, `[SCOPED_PLAN_SLOW]` is
  the route of a planner walk. A `shrine=` of 15-30 ms is the one scan per town after a start.
- **Debug mode:** `/cavebot reload debug,<Bot Name>` isolates that ONE bot (everything else stays
  hibernated with no tasks) and streams verbose `[BOT:DBG]`/`[BOT:EVT]` telemetry plus a live ASCII
  heartbeat grid to the server log (`journalctl -u canary` on Linux). `debug,N` takes N arbitrary
  bots instead; `debug off` returns to the full population. See §12 for the full sequence and the
  hibernation/reload gotchas.
- **Chat console logging:** `botChatVerboseLog = true` logs every chat line.
- **DB telemetry:** `botTelemetryEnabled` (default **false**) gates best-effort
  writes to `bot_chat_emissions` (offline dup-rate measurement only — never read
  by runtime logic). Leave off in production. It has been off since 2026-06-22
  (faaf0d585), which is why that table has no newer rows: config, not breakage.
  Reply acceptance reads the always-on `[CHAT_REPLY]` journal lines instead.
- **Perf telemetry:** set the environment variable `BOT_PERF_TELEMETRY=1` to log
  dispatcher/jitter timing. Off unless explicitly set.
- **Walk desync (#144):** when a queued step fails (a creature on the next tile), the server
  has already popped that direction and only cancels the walk for a real client. A bot has no
  client, so its awake tick checks whether it stands where its consumed directions lead. If it
  does not, but it still stands on the planned line, the same walk is queued again (a bump, no
  search). This happens at most 3 times per blocked tile, so a creature that moves on is walked
  past. After that, or when the bot is off the line, the rest of the queue is dropped and the
  state handler re-plans from the real tile. A bot gets at most 2 such re-plans per 2 s window.
  The window doubles, up to 16 s, while the re-plans keep happening on the same tile. Over that
  budget, stock behavior applies. The FC
  machine, an in-flight walk-pause and stock follow are left alone. Every 60 s the journal logs
  `[WALK_DESYNC] 60s count= replans= bots= retried= cleared= cooldown= dropped= tracked= gate= gatebots= gatecells= gatetop= fast= gateBounce= gateMaxRun= gateAbandon= gateAbandonTotal=`. It also logs
  up to 20 per-event `[WALK_DESYNC] <bot> at=… expected=…` lines per window. Only awake bots
  are affected, because a hibernated bot has no walk queue.
  - **Gate bounces (#325):** `gate=` counts the desyncs whose expected tile is a scripted step-in
    cell (a MoveEvent on the position, or on an aid/uid an item there carries). That is what a
    quest barrier or a storage-gated teleport does to a bot without the storage: it puts the bot
    back. `gatetop=(x,y,z)xN` names the most-hit cell, and per-event lines carry ` gate=1`.
    Acceptance is about 0. A non-zero cell is a gate to grant in `data/bot/authored/bot_storages.csv`.
  - **Unreachable gate (#328):** a BOUNCE is a desync at a gate cell (a scripted step-in cell, or a
    level door above the bot's level) after which the bot stands off its line or nothing on the cell
    refuses it (the cell let it in and a script put it back; a crowd refuses, so it is no bounce).
    A gate whose level is known and above the bot's (a level door, a `gate_cells.csv` cell within 1
    tile) is abandoned on the FIRST bounce: counting was not enough live, because after a few bounces
    the walker backs off (oscillation guard, desync budget), and a forced lv-8 hunt 1218 was later
    teleported past the Goroma barrier by its travel. Any other gate: 8 bounces at one gate (cells
    within 1 tile) inside 120 s. Then the bot abandons the target: a hunt
    aborts (`abortHunt "unreachable gate"`: home to the temple, never a recovery walk, which
    live picked the same hunt's route back into the gate; then the normal reroll), a party support leaves its
    party (`exitPartyHuntMode reason=unreachable_gate`), a route / travel is dropped, an idle walk
    target (a goto, a POI) is cleared. The gate stays shut: bots never pass a level gate. Journal:
    `[GATE_BOUNCE] abandon bot= lvl= cell= gateLevel= bounces= secs= state= hunt= phase= target=
    party= -> hunt_abort|party_exit|route_drop|walk_drop`, and the 60 s line ends `gateBounce=
    gateMaxRun= gateAbandon= gateAbandonTotal=`. Acceptance: `gateMaxRun` <= 8 in every window (before
    the fix a level-8 bot sent at the Goroma barrier bounced 104 times in 3 min and kept going).
  - **What refused the step (#357):** every per-event line carries `ret=<ReturnValue> blocker="..."`,
    read back from the map one tick after the failed step (not through `Tile::queryAdd`, which has
    side effects): `bot|player|monster|npc '<name>'`, `item <id> '<name>'[ door| movable]`, `no tile`,
    `no ground`, `house N not invited`, `pz-locked, ...`, `rooted`, `floorchange|teleport tile
    (bounced)`, `none found` (nothing refuses now: the blocker has moved on), or `off line` (not
    probed). A refusal that cannot change within the retry window (no tile / ground, an immovable
    non-door solid item, an uninvited house, a floor-change / teleport bounce) skips the 3 retries
    and re-plans at once: the line ends ` fast=1` and the 60 s line counts `fast=`.
  - **Movable blocking items (#368 item 3, #377 item 6):** a bot's path query ignores MOVABLE solid items
    (`FLAG_IGNOREBLOCKITEM`: the planner, the zgraph and the navdump all read a movable statue or crate as
    floor), while the walk step refuses them. So before each step the awake tick checks the next tile:
    when it is solid only because of movable items, `pushMovableBlocker` (bot_liveness.cpp) drags them to
    a free neighbour tile through `Game::playerMoveItem`, with every check a client's drag gets (adjacent,
    throw range and sight, the onMoveItem callback / event, NOTMOVABLE / uid). It tries sideways tiles
    first, then beside the bot, then ahead, and the walk's own next tiles last. It never drops an item on
    stairs, a hole, a teleport, a scripted step-in cell, a house tile or a creature, and never deletes one.
    (The old code was `Monster::pushItems` on BLOCKPATH tiles only: a solid-only item never qualified, and
    an item it could not push was deleted from the map.) When no push is possible (no free tile, a house,
    a script refuses the move) the cell is avoided by the live A* adapters for 120 s
    (`s_moveBlockerAvoid`, read as a wall only while the tile is still solid). The probe then reads it as
    permanent (`blocker="item N '...' movable avoided" ... fast=1`), so the re-plan routes round it at once.
    Journal: `[MOVE_BLOCKER] bot= item= at= state= hunt= -> push to= | route why=no_free_tile|refused|house
    | fail` (at most 30 lines per 5 min) and `[MOVE_BLOCKER] summary push= route= fail= avoided= (per 5min)`.
    `fail` = a re-planned walk bumped into a cell that was routed round over 3 s earlier: a planner that
    does not read the set (stock `getPathTo`, 2 call sites). Acceptance: `fail=0`, and no per-event
    `[WALK_DESYNC]` line with `blocker="item ... movable"` repeats on the same tile more than 3 times.
    #410: the zgraph flood predicate (`zFloodPassableCellEx`, so the bitmap, the components, the oracle and
    the door search) now also reads a cell whose only solid things are pushable items (`Item::canBeMoved`:
    movable, no uid, not aid 100; never in a house) as passable, so `goto` and `[WP_ORACLE]` see through
    hunt 1282's statue (ZCACHE v24: the first boot rebuilds the cache). The door BFS weights the push
    lexicographically: pass 1 treats such cells as walls, and only when it fails (frontier or budget)
    after touching one does pass 2 admit them (cells in `s_moveBlockerAvoid` stay walls).
    `[MOVE_BLOCKER] flood 5m pass2= reached= avoidedCells=`.
    No virtual twin: a hibernated bot moves waypoint to waypoint without tile steps, so it never meets one.
  - **Which gates hold for a bot:** `Player::getStorageValue` returns **999999** for any key a bot
    has never set, so every `>= N`, `< N` and `~= -1` check (quest doors included) already lets a bot
    through. Only exact checks (`== N`, `~= N`) and timers (`< os.time()`) still hold. Those need a
    `bot_storages.csv` row. The #325 sweep (`botnavsim zroute --batch FILE --trig` over every enabled
    hunt and city-route leg) found two such gates on bot routes: the Goroma barrier (#322) and the
    Pythius teleport. Level doors still hold: `closing_door.lua` re-checks the real level on step-in.
  - **Doors in the planner (#341):** `BotEngine::doorKind` classes every `getDoorTable()` id as
    key (locked or closed), custom, quest or level, and `doorAdmitsBot` says what each does for a
    bot. Key-LOCKED doors are passable like every other door now (`key_door.lua` opens them for a
    bot without a key), in the flood bitmap, the components, the step tables and the world navdump
    (`ZCACHE_VERSION` 18). The static layers are the view of a bot that passes every gate. The
    per-bot gates live in the door BFS (`zFindDoorsOnPathImpl`: `plannerLegDoors`,
    `zFindDoorsOnPath`), which reads the live door's aid: a quest door needs an aid, and a level
    door needs an aid and `level >= aid - 1000`. A refused door is a wall to that BFS, so an
    under-level bot's leg goes round or fails before it walks. The portal graph's components
    still merge through level doors, so the z-planner can pick a route an under-level bot's leg
    then refuses. House doors stay out: the BFS house guard and `Door::canUse`. Telemetry:
    `[KEY_DOOR] opened|FAILED ... opened= failed=` (failed should stay ~0) and
    `[DOOR_GATE] refused <kind> door ... aid= for level ... total=`, each at most once per 30 s.
    Offline: the world dump flags level doors `NAV_LEVEL_DOOR`, and `botnavsim --level N` walls
    the ones a level-N bot cannot pass (no `--level`: every door open).
  - **Level-gated rooms (#344):** owner rule, level requirements stay and the SELECTION is gated.
    `bot_levelgate.hpp` (shared with `botnavsim levelrooms`) builds, at the end of
    `buildZPortalGraph`, the rooms only reachable through a level door: every level door is a
    wall, each door side is flooded (8-connected, crossing portals both ways, budget
    `LEVEL_GATE_FLOOD_BUDGET` = 20k cells), a side over budget or holding a temple / travel arrival
    point is WORLD, and a bounded region's gate = the bottleneck door level from WORLD (regions
    WORLD cannot reach through doors get 0, never refused). The level doors are cached
    (`ZCACHE_VERSION` 19). Uses: `zPlanFullRoute` refuses a target in a gated room above the bot's
    level (unless the bot is in that room) and excludes portals inside such rooms; `selectNextPOI`
    (static POIs, NPC visits, fishing) and roam legs skip such targets (`levelGateRefuses`); a hunt
    whose authored route WALKS into a gated room (same floor, not on/after a use_with / npc /
    teleport row, which is how Yalahar's quarter gates get in) has `levelMin` raised to the gate,
    so every hunt picker (live, virtual, party) honours it. Per-bot safety net: when
    `ensureZLegPlan`'s gated door BFS cannot reach the planned hop but reaches it with every door
    admitted, the hop is refused for that bot (`GateRefusedHop`, 10 min, within 40 tiles of where
    it was refused), the walk replans without it, and no global portal quarantine is charged.
    Plans that excluded a portal for the level are cached per bot, never globally. Telemetry:
    `[LEVEL_GATE] built ...` and `hunts: ...` at boot, `[LEVEL_GATE] skip <site> ...`,
    `[DOOR_GATE] refused target ...`, `[DOOR_GATE] refused hop ... repeatHops=` (must stay 0; a
    repeat logs `[DOOR_GATE] REPEAT hop`). `/cavebot levelgate [x,y,z]` prints the index, the
    counters and one cell's room. An aid-0 LEVEL door (level_door.lua refuses every player) is
    not flood-passable (`ZCACHE_VERSION` 20).
  - **Level-gate follow-ups (#346):**
    - *Sealed quest doors.* An aid-0 QUEST door with no unique id is a wall in every map-wide layer
      and in the navdump (`zDoorSealed`; quest_door.lua needs `item.actionid > 0` for everybody,
      bots included). A door's aid falls back to the startup tables `startup/tables/door_quest.lua`,
      `door_level.lua` and `item.lua` (41 quest doors are stamped from ItemAction; stamped by `map_attributes_loader.lua`'s onStartup) when the item has
      none yet, so the rule does not depend on the sweep running after that script (it does:
      `Game::start` follows `GAME_STATE_INIT`). The FNV key of EVERY startup table plus the loader
      (`startup/others/functions.lua`) is in the cache header (an edit to any of them rebuilds the
      cache); `ZCACHE_VERSION` 21. Boot line (fresh build): `[DOOR_CENSUS] quest:
      doors= aid0= sealed= uidOnly= tableAid0= | level: ... | stamps=N`; `tableAid0=0` = the script ran first.
    - *Door stamps (#354, `ZCACHE_VERSION` 23).* An aid stamped by any OTHER script (and the list of tables
      `map_attributes_loader.lua` loads, which is outside the key) is covered too: the sweep records every
      quest / level door cell with the raw aid and uid it read (`stamps=`), the cache keeps the list, and a
      warm boot re-reads those cells (open ids map to their closed id) and rebuilds on any difference:
      `[ZGRAPH] door stamps verified: cells=N changed=0` or `[ZGRAPH] door stamps changed: ... first=(x,y,z)
      aid A->B ...: rebuilding`.
    - *Quest aids on level-door items (`ZCACHE_VERSION` 26).* The Dream Courts Seven Keys doors
      (`actions_questDoors.lua`, aid 23101) are gate-of-expertise items 30033-30036, which sit in
      `LevelDoorTable`, so `aid - 1000` read them as "level 22101". Owner rule (bots pass quest / item
      gates, level stays): `botnav::isQuestAidOnLevelDoor` (bot_levelgate.hpp) makes such a door a QUEST
      door in `zDoorGateOf`, `doorAdmitsBot`, the level-gate index, the navdump and `botnavsim --level`;
      `closing_door.lua`'s step-in passes a bot on these aids (FORK_DELTA). Real players unchanged.
      Telemetry: `[DOOR_CENSUS] ... onLevelItem=5` plus one `[QUEST_DOOR_BYPASS] census:` line per door on
      a fresh sweep; per use `[QUEST_DOOR_BYPASS] bot= door= aid= at= result=opened|through|refused`
      (bot_nav.cpp; `through` = the script teleported the bot past an unchanged door) and
      `[QUEST_DOOR_BYPASS] stepin bot= ...` (closing_door.lua). Unlocks court hunts 2140/2143/2144.
    - *Scripted crossings.* The index cannot see a scripted gate (Yalahar quarter gates, levers,
      elevators, machete grass), so every use_with / action / machete row of an enabled hunt or a
      city route links the walking row before it to the walking row after it, and the floods cross
      the link both ways, cell to cell (`buildLevelGateLinks`). Refused: a mechanism on a door or next
      to a level door, a side row that is a level door or no floor cell, a before-row that cannot walk
      up to the mechanism without a level door, and a pair (or an after-row and its mechanism) that
      only a level door separates (`throughDoor=`). `[LEVEL_GATE] links: ...` at boot; `botnavsim
      levelrooms --authored DIR [--links 0] [--showlinks]`.
    - *Cached index.* The index is in the zgraph cache (`ZCACHE_VERSION` 22, 23 since #354) under the hash of its
      inputs (level doors, portals, sorted seeds, sorted links, budget, `LEVEL_GATE_ALGO`, the
      bitmap's totals); `[LEVEL_GATE] loaded from cache|built: ... index N ms, total M ms`.
    - *Level refresh.* `bot.cachedLevel` follows the Player's level on every awake tick
      (`syncBotLevel`, also at register / activate / wake). Bots never level from experience, but
      `setLevel`, `removeExperience` or a death loss change it; a change drops the bot's refused
      hops and per-bot negative plans, a fall also replans the leg / hop / floor change in flight
      (level_door.lua itself admits every bot), and it logs `[LEVEL_SYNC] bot= level A -> B site= roomsOpened=
      roomsClosed=`. Test hook: `/cavebot <bot> setlevel N` (memory only until the next save);
      `setlevel N nosync` (#354) skips the sync, so the awake tick logs it (`site=tick`).
  - **Keep-distance moves avoid step-in tiles (#420):** the retreat (A* burst and single step), the
    kite backtrack and the keep-distance band approach refuse a path over a floor change, a teleport
    item, or a step-in MoveEvent cell (`botIsStepTriggerCell`: registered on the position, or an
    action / unique id with a MoveEvent). 2068's retreat near (33183,31193,7) stepped on a scripted
    teleport (no `TILESTATE_TELEPORT`) and landed on z14, 68 tiles off, which ended its LEAVING leg.
    `[CHASE] 60s ... hazard=` counts the moves refused for a MoveEvent cell.
  - **Patrol look-ahead stops at action rows (#344):** the look-ahead skip (`advanceHuntWaypoint`,
    `followWaypoints`) never jumps over a floor-change, door, use_with, machete, action, NPC or
    teleport row (`isLookaheadBarrierType`): the action only runs on arrival. `[LOOKAHEAD_HOLD]`
    counts the skips the old scan would have made.
  - **...nor over an out-and-back spur (#413):** the scan stops at the first row farther from the
    bot than max(`PATROL_LOOKAHEAD_SPUR_MIN` = 4, the distance to the row it is still walking to).
    #420: the floor was 10, so the spur's tip was never protected (1278 at (32851,32501,9), walking
    to 521 at 8 tiles: 522 was 9 tiles off and the scan skipped 521/522 to 523). Offline (bot on each
    patrol row, every hunt) the look-ahead skips fall 918 -> 793 (-14 %).
    A row the bot drifted past lies around it; a far one means the route leaves and comes back, and
    the nearby row after it is the way back (1278 skipped its cask spur, wp 519 -> 526).
    `[LOOKAHEAD_SPUR] ... kept wp a/n: row r is d tiles off (limit L), old scan would skip to s
    total=` (30 s rate limit) counts the skips held back.
  - **...nor over the tip of a spur the bot is inside of (#425):** the distance floor above loses to a
    bot standing between two close rows (round 11: 1278's bot at (32856,32500,9), 3 tiles from 521 and
    4 from 522, skipped both to 523). The scan is one dependency-free function now
    (`bot_lookaheadcore.hpp`, `botla::scan`), shared by both call sites and `botnavsim lookahead`.
    `botla::tipCut` refuses a match whose skip would cut an out-and-back spur, from the route alone:
    base = the row behind the cursor (<= 8 back, same floor, no floor change or 50+ tile jump between)
    nearest the match; tip = the skipped row farthest from the base. Refused when the tip reaches more
    than `PATROL_LOOKAHEAD_TIP_MARGIN` (5) tiles farther from the base than the match and the bot is
    still nearer the base than the tip (it has not been out there). Offline (236 enabled patrols,
    `botnavsim lookahead --dump p341_world.bin --authored data/bot/authored`): -2.7 % skips (bot on every
    walkable tile within 5 of each cursor row) / -12.2 % (bot on a later row) vs #420; 1278 `--rows 522`:
    0 skips over the tip (was 13 + 21). `[LOOKAHEAD_TIP] bot= site kept wp a/n at=(x,y,z): skip to s would
    cut the spur tip row t (D tiles from base row b, the match M, the bot B) -> no skip|skip to k total=`
    (30 s rate limit); a verbose bot logs `Look-ahead kept wp a/n` once per cursor.
- **LEAVING clocks pause in combat (#413):** while `doHuntLeaving` holds the walk for a hunt target,
  the time is credited to the 300 s (quest 1200 s) phase budget and to the 30 s per-row stuck clock
  (<= 2 s per tick, so a hibernation gap is never credited). Total credit is capped at the budget,
  so a bot that never stops fighting still times out, at 2x. `[LEAVING_COMBAT] bot= script= wp=a/n
  fight=Ns credited_total=Ns cap=Ns episodes= phase_age=Ns` per fight; the timeout line reads
  `Phase timeout (300s, +Ns combat credit)` plus `[LEAVING_COMBAT] ... timeout`. TRAVEL_TO is
  unchanged.
- **Planner legs to a map teleport:** the leg (`ZLEG`) is walked up to the teleport and the floor-change code steps
  onto it (`FC_STEP`, then `PLANNED HOP OK`). It used to end in a TELEPORT waypoint, which is a jump from any distance, and a
  teleport that stays on its floor (the force field at 32965,32596,7 into the Forbidden Lands) counted as failed because the
  floor had not changed: three tries, then blacklisted. `cameOutOfTeleport` now recognises the landing.
- **Planner-leg chunks along the walk-step field:** a planner leg (`PLEG`, both `ZLEG`s)
  keeps a walk-step field rooted at its current waypoint for its stuck clock. When goTo has to
  chunk a walk toward that waypoint, it aims the chunk 12 steps down the field (a tile on a
  shortest walk, arrival 1), not at the straight-line point. The straight-line point sent the Thais
  temple → stair (32350,32246,7) walk into the dead-end room at (32360,32241,7), 75 steps from the
  stair. The leg's stuck clock also counts walking: steps walked without getting closer re-arm it,
  up to the best distance + 16 steps (24..120). A bot that stands still still times out. Every
  60 s: `[WP_FIELD] 60s chunks= steer= miss= rearm= timeouts=` (steer = the field aimed more than
  3 tiles off the straight line; timeouts should stay near 0). Offline: `botnavsim walk --field`,
  `botnavsim fieldcheck` (run_suite.sh gates both).
- **WP_RECOVER keeps rows in sequence (#422):** when the walker cannot reach an authored route's
  waypoint, `recoverUnreachableWp` walks the step field to a candidate row (the cursor and the plain
  node/stand rows after it, up to the first action row). It used to take the NEAREST one, which on a
  route the bot was still on skipped rows: hunt 71 travel_from wp 37 -> 38 is a 58-step dogleg
  beyond the direct-first band, the chunked walk failed 9 tiles out, and recovery jumped wp 38 -> 42
  (28 steps), so the trainer-room pause rows were never walked. It now takes the EARLIEST row whose
  walk is <= nearest x 2 + 32 steps; the nearest only when the rows before it are unwalkable or far
  behind. `[WP_RECOVER] ... skipped=a-b|- nearest=N kept=K` (skipped = 1-based rows jumped over, the
  cursor's own row included; kept = rows the old pick would have skipped); 60 s totals in
  `[WP_NAVFAIL] ... recoverSkipped= seqKept=`.
- **Recovery route pick (#247):** when a hunt aborts far from town, `findNearestRecoveryRoute`
  borrows a nearby script's waypoints as a way home. It now ranks candidates by walk steps from the
  bot to the waypoint the route starts at (one step-field flood from the bot). A start on the
  bot's floor component but outside the flood ranks after every walkable one, and an unreachable
  start is never picked (the caller teleports instead). A travel_from match starts at that
  waypoint. A travel_to match starts at travel_from[0], which is rarely walkable. Each search logs
  `[RECOVERY_PICK] … pick= start= steps= reach=walk|comp|legacy … old= oldReach=`. `old` is what
  the pre-#247 Chebyshev rule would have picked. Offline: `botnavsim recovery --positions FILE`.
- **Deferred rescue teleports (#104, #251):** a rescue teleport (`teleportToTemple`, party
  follow, `/cavebot <bot> rescue`) whose landing is on a watcher's screen is deferred. While the
  bot is unwatched where it stands but the landing is still watched, the engine searches for an
  off-screen staging tile near the landing (`chooseAssemblyStagingPos`, up to 24 A* checks). Since
  #251 that search backs off per bot: 1 s, 2 s, 4 s, 8 s, then every 15 s. Before #251 it ran every
  tick and logged ~10 `[TPSAFE] partyFollow could not place` lines per tick (8,770 in 90 s for one
  bot at the Issavi temple). "Is the landing still watched?" is still checked every tick, so the
  jump happens as soon as the watcher leaves, and the deadline (`botRescueMaxDeferSec`, 90 s) gets
  one last search first. `[TPSAFE] <site> could not place` is rate-limited to one line per bot
  per 30 s with a `(+N more ...)` count, and the 5-min `[TPSAFE] ... lastResort=` summary still
  counts every occurrence. `[RESCUE_TP] done ... stageTries=N` shows how many searches a rescue
  needed.
- **Engine teleports drop the walk (#391):** every engine jump of a bot goes through
  `botEngineTeleport` (the `BOT_TELEPORT` macro, `rescueTeleport`'s direct and deferred jumps, the bed
  wake): it drops the queued steps (`listWalkDir`), the walk event, a pending walk-pause replay, the
  mid-walk observed roll and the desync track BEFORE the jump. A server teleport stops the walk event
  but keeps `listWalkDir`, and the engine sites write `bot.currentPos` themselves, which hides the
  jump from `processBot`'s teleport detection, so before #391 a dead queue froze the bot on the
  landing tile: `/cavebot <bot> stop` → temple, and the next journey stood 5 min until `TRAVEL: Global
  timeout`, then `IDLE: Clearing stale walk queue (6 steps)`. (#211 had fixed only the operator
  `teleport`.) `stop` itself now also runs `commandResetWalk` like `teleport`/`goto`/`pin`, so a stop
  without a hunt (no temple jump) drops the walk too (`[CMD_WALK_RESET]`). Telemetry: `[TP_WALK]
  teleports= dropped= steps= pauses= residual= staleClears= staleAfterTp= (per 5min)`, and a `[TP_WALK]
  stale bot= steps= sinceTpMs= tpSite= stuck= state= at=` warning whenever doIdle clears a stale queue
  within 6 min of an engine teleport; `stuck=1` (the bot never left the landing tile) is the #391
  signature and the only kind `staleAfterTp` counts. Acceptance: `staleAfterTp=0` and `residual=0`
  over a 60-min soak.
- **Per-bot cost watchdog (#101):** `processBot`'s own timer (the one behind `[PROCBOT_SLOW]`, now in
  microseconds; no extra clock read) feeds a per-bot EMA and a 60 s sum. Every 60 s one
  `[BOTCOST] window=60s sampled= totalMs= medianUs= act= | top1='<bot>' ms= calls= ema= max= share= x<ratio>`
  line (top 3), and every `[TICK_SLOW]` is followed by `[BOTCOST] slow_tick ... worst='<bot>' us=`. A bot
  with >= 250 ms of `processBot` in a window and >= 10x the median awake bot gets a `[BOTCOST] outlier`
  line (`action=watch` on the first window). With `/cavebot botcost act on`, two flagged windows in a row
  relocate it (`action=relocate`: the `stop` teardown + temple, 30 s rest), and two more after that rotate
  it out (`action=rotate`: hibernated). Never in anyone's view: both ends of the relocation must be unseen
  (no cast viewer, `rescueWatched` at the bot and at the temple), party members, pinned, fighting and
  rescue-pending bots are held (`action=held why=...`), and `hibernateBot` keeps its #275 refusal.
  **Owner decision (#395): `act` stays off.** Expensive bots are logged with the reason, never turned off.
- **Why a bot is expensive (#395):** every top-N, `outlier` and `slow_tick` line ends with the reason:
  `state= [phase= hunt=<id>:'<name>' wp= [recovery]] act=<activity> [travel=<phase>-><town> | route='<dest>' |
  poi='<name>' | party=<role>] [fc] town= pos=(x,y,z) watch=cast|seen|no pin=0|1 bk=<bucket>:<ms>ms/<n>x/<pct>%,...`
  (`slow_tick`: the buckets of that one call, in `us`). `act` is what the bot is doing at the window's close:
  idle, walk, route, poi, fishing, house, shrine, roam, advstone, travel, hunt_prep, hunt_travel,
  hunt_patrol, hunt_leave, hunt_resupply, combat, flee, pk, party, dead. `watch=seen` = a real player or
  cast-watched bot on screen at the bot's last walk-observed check (< 5 s old).
  **Cost buckets** (`bk=`, the top 2 of the bot's window): each `processBot` call is split into SELF time
  (a scope's time minus the scopes nested inside it), so the buckets of a call add up to the call:
  `path` (A* kernel: `botJitterPath`, `botGetPathMatchingCond`, the #166 blocker probe), `zplan`
  (`zPlanFullRoute`), `fc` (`handleFloorChange`), `spect` (spectator-cache refresh and walk-observed scan,
  credited from their existing timers), `target` (`scanAndAttackMonster`, `hasNearbyReachableTargets`),
  `combat` (`doCombat`, `doFleeing`, `doPKAttack`), `wp` (`followWaypoints`, `followCityRoute`), `recover`
  (`recoverUnreachableWp`, `recoverOffFloorWp`, `findNearestRecoveryRoute`, `recoverStrandedBot`), `chat`
  (`tryEmitChat`), `party` (#410: `doParty`, the party state machine: follow, the party-hunt roles, trail
  follow, spread, AoE reposition), `poi` (#410: the IDLE POI pick and walk start: `selectNextPOI` incl. the
  `_npc_visit` approach resolve, `beginPoiWalk`, and the `planScopedWalk` start of a planner walk, i.e. its
  door search / leg flood), `other` (the rest of `processBot`: the state machine itself). Acceptance for
  #410: a live party's windows show `party` + `path` + `target` and `other` < 30 % of them. Work outside `processBot`
  (heal, virtual sim, admin / town-pick jobs) records nothing. The window line now reads
  `[BOTCOST] window=60s awake= sampled= totalMs= medianUs= act= bk=<server top 3> scopes= ovh=<%> | top1=...`;
  `ovh` is the measuring's own estimated cost (2 clock reads + ~3 ns per scope, ~15 ns per call, the
  clock cost measured at load and at each rollup) as a share of `processBot` time. With every bot asleep
  (nothing processed) the line is still written once a minute (#386): `[BOTCOST] window=60s awake=0
  sampled=0 act=off`. A/B switch: `/cavebot botcost buckets on|off` (default on, resets at engine load;
  off = `bk=off`, every scope a null test).
  **Rollup, every 30 min:** `[BOTCOST] rollup span= windows= empty= avgSampled= totalMs= calls= meanCallUs=
  slowTicks= flagged= clockNs= scopes= ovh= buckets=<all 12>` (#410: `clockNs` is the fastest of 5 batches
of 400 reads; one 2000-read batch read 24.9-62.7 ns because a preemption inside it was averaged in. It
only feeds `ovh=`, which stayed 0.08-0.10 % across that spread), then `[BOTCOST] rollup by_state` (exact:
  the state, or hunt phase, each call started in), `[BOTCOST] rollup by_activity` (each bot-window under its
  `act` at close; `bw` = bot-windows), `[BOTCOST] rollup top_bots` (top 5: ms, share, worst window and its
  activity / hunt, outlier windows, top 2 buckets) and `[BOTCOST] rollup top_hunts` (top 5 by bot-window
  cost). `/cavebot botcost` shows the last window and the last rollup header.
- **Planner `why` (#40):** every activity roll, hunt pick (live and virtual) and POI pick writes a
  fixed per-bot ring slot (no allocation, nothing logged). `/cavebot <bot> why [hunt|poi|reroll]` prints
  it; a hunt's end or abort stamps its outcome, and a watched bot (`audit watch`, kind `decide`) also
  gets a `decide what=hunt_outcome` record in the audit stream. A POI record's `considered` is the town's
  POI list plus the dynamic spots offered that pick (depot outside, boat, NPC, water, house, shrine), so
  `eligible <= considered` (#386: dynamic spots used to count as eligible only).

---

## 15. Data sources — files vs. database

**Authored bot data is in git, not MySQL.** Since the BOT_CSV migration
(2026-08-14) the engine loads `data/bot/authored/*.csv` — hunt scripts and their
waypoints, city routes, POIs, equipment, town mapping, travel positions. See §6c
for how to add to it and `tools/bot_csv/validate.py` to check it.

This distribution ships **no** MySQL copy of that data and no legacy tables for
it — the CSVs are the only source of truth. A query against `bot_hunt_scripts`
will fail with `ERROR 1146 … doesn't exist`; that is expected.

> Want SQL for ad-hoc surveying? Load the CSVs into a *scratch* database with
> `tools/bot_csv/import_to_mysql.py --db canary_scratch --create` and query that.
> Keep it scratch: MySQL is downstream of the files, never upstream.

**Live MySQL tables**, all still written at runtime:

| Table | What |
|---|---|
| `bot_hunt_script_stats` | `successful_hunts` / `total_kills` per script — generated telemetry, split out of the authored table by BOT_CSV. See EXTENDED §"Hunt Success Tracking" |
| `bot_nav_events` | navigation-failure counters (stuck, teleport fallbacks) |
| `bot_market_item_prices` | market price reference |
| `bot_active_players`, `bot_state_persistence`, `bot_startup_config` | runtime population + persisted state |
| `bot_commands`, `bot_test_commands` | the admin command queue |
| `bot_house_origin`, `bot_house_origin_items` | house-reclaim layout snapshots |
| `bot_chat_emissions`, `bot_hub_presence_60s` | telemetry |

Plus `cast_broadcasters` for the cast system. Bot characters live in the stock
`accounts` (id `65000`) and `players` tables.

To re-seed the bot population at a different size/name-set, see
`tools/bot_population_generator/`.
