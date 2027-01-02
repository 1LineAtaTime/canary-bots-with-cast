# FORK_DELTA.md: every way this repository deviates from upstream canary

Rebuilt for the 15.25 port (#128, #157) from `implementation_plans/upstream_1525/FORK_DELTA_INVENTORY.md`.

- **Upstream base:** `46493d460` (upstream/main 2027-01-01, CLIENT_VERSION 1532, SERVER_RELEASE_VERSION 3.7.1), taken with
  real merges. The bases before it were `83be54080` (2026-12-31) and `666a60f6f` (2026-11-05, CLIENT_VERSION 1525).
- **The rule:** after every `git merge upstream/...`, a conflicted or semantically touched file MUST have a row here.
  `tools/fork_delta_check.sh` fails when an upstream file the fork modifies has no row (rule 2), and when a file
  under `data-otservbr-global/migrations/` does not exist upstream (rule 1).
- **New upstream file:** take theirs. **File listed here:** resolve per its note, keeping the fork hook.
  **Everything else** should not conflict.
- **Runbook for the next sync:** PORT_PLAN.md section 11.

## Rules that are not per-file

1. **No fork-owned numbered migrations.** The bot schema lives in `database/bots/*.sql` (idempotent), so
   `db_version` tracks upstream only (#150). A database last used by the 15.00 bot server is reconciled once with
   `database/bots/91_upstream_1525_schema.sql`.
2. **Binary and `.so` are always rebuilt together.** Upstream inserts config keys mid-enum on every sync, which
   shifts every BOT_* ordinal. The #58 ABI tag hashes every `src/*.hpp` + the toolchain, so the loader refuses a
   `.so` built against another header set. `.so` reload is not a deploy tool: deploy is stop + copy + start.
3. **Lua sees bot config keys by name** (`config_functions.cpp`, #154), not through magic_enum, whose range stops
   at ordinal 500. A new BOT_* table must be added to `BOT_ALL_CONFIG_KEY_TABLES` (bot_config_keys.hpp), and every
   `configKeys.BOT_*` read by Lua must be in the self-check list at the top of `data/scripts/lib/bot_system.lua`.
4. **Bots never enter upstream's LivestreamManager.** Cameras on bots use our cast path ("bot camera"); human
   casters use upstream's livestream. Our human `/cast` is optional (#163, cast C2): `allowPlayerCast`
   (config.lua, default false) gates it in ONE place, `Player::canCastBroadcast()` (bots always pass). With it off
   `setCastBroadcasting(true)` refuses a human, so no human `cast_broadcasters` row and no human fanout ever exist;
   `Player::onThink` stops a human cast still running after a reload; the `@cast` list and routing skip humans.
5. **Cast fanout survives every `Player::send*` rewrite.** Put `forwardToCastViewers` before any new `!client`
   return; keep the `castViewers.empty()` early-outs; a new `send*` that a camera would see gets a fanout.
6. **Upstream workflows that act on a repository** are guarded to `opentibiabr/canary` (F-CI), never deleted.

## Files new in the fork (no upstream counterpart, never conflict)

`src/creatures/players/bot/*` (engine TUs, impl/interface/loader/platform/pathcore/navdump/walksync/host headers),
`src/database/botdatabasetasks.*`, `src/database/botpositionstore.*`, `src/game/game_bot_market.cpp`, `src/config/bot_config_keys.hpp`,
`cmake/BotEngineAbiTag.cmake`, `src/creatures/players/cast/*`, all bot Lua/data (`data/scripts/**/bot_*`,
`data/bot/**`, `data/bot_chat/**`), `database/bots/**`, `deployment/**`, `tools/**`, `implementation_plans/**`.

## Modified upstream files (the re-apply set)

`+/-` = lines vs `666a60f6f`.

| File | Family | +/- | Hook / re-apply note |
|---|---|---|---|
| `CMakeLists.txt` | O1 build | +12/-1 | ccache default + bot source lists. Take upstream's toolchain/vcpkg changes, keep our two hooks. |
| `cmake/modules/CanaryLib.cmake` | O1 build | +11/-1 | `-rdynamic` on the core so the `.so` resolves Player/Game/... from the executable. |
| `src/creatures/CMakeLists.txt` | O1 build | +276/-0 | `bot_engine` target: SHARED `.so` on Linux (own PCH, `-fPIC -fno-lto -fno-gnu-unique`, ABI tag #58, #50 POST_BUILD symbol gate), STATIC on Windows (`/MT /bigobj /utf-8`, `setup_target`). Keep upstream's target changes; re-apply ours as one block. |
| `src/database/CMakeLists.txt` | O1 build | +3/-1 | Bot DB task sources (`botdatabasetasks.*`, `botpositionstore.*` #284). |
| `src/game/CMakeLists.txt` | O1 build | +1/-0 | `game_bot_market.cpp` source. |
| `tests/unit/players/CMakeLists.txt` | O1 build | +1/-0 | `cast_publisher_test.cpp` (kept next to upstream's tests). |
| `config.lua.dist` | O3c bot-config | +890/-0 | The bot block (all `bot*` keys, cast/camera keys, server tweaks) on top of upstream's file. Keep upstream's new keys; production `config.lua` gets the same additions by hand. |
| `src/config/config_enums.hpp` | O3c bot-config | +125/-1 | BOT_* X-macro tables expanded AFTER every core key (and the non-table fork keys at the very end). Upstream inserts core keys mid-enum on every sync: that is fine for the paired binary+.so rebuild (the #58 ABI tag hashes every `src/*.hpp`, so a skewed pair is refused) but pushes bot ordinals past MAGIC_ENUM_RANGE_MAX (500) -> see `config_functions.cpp` (#154). New upstream keys go BEFORE the bot tables. |
| `src/config/configmanager.cpp` | O3c bot-config | +184/-0 | X-macro loader for the BOT_* tables + cast keys + the cast-operator startup warning (before upstream's deferred callbacks). |
| `src/lua/functions/core/game/config_functions.cpp` | O3c bot-config | +17/-0 | #154: registers every bot config key in Lua `configKeys` BY NAME (magic_enum stops at 500). |
| `src/main.cpp` | O3 lifecycle | +7/-0 | Touch `g_dispatcher()` before `inject<CanaryServer>()` so the Dispatcher singleton outlives Game at exit (Game is first built by ServiceManager -> `Signals::asyncWait`; `~SpawnNpc` calls `Dispatcher::stopEvent`: ASAN heap-use-after-free on every SIGTERM, P5 #160). **Candidate upstream report** (same code at the pin). |
| `src/creatures/creature.cpp` | O3 lifecycle + O7 cast | +16/-1 | `onAttacking` bot guard (woken-bot login protection). `getStepDuration`: a bot with a real cast viewer steps `BOT_CAST_STEP_EXTRA_MS` (10) slower, matching OTClient's local-player step overhead so the camera never runs behind (per-step hitch on fast bots). Keep the hook after `walk.duration`, before the diagonal factor. |
| `src/creatures/creature.hpp` | O3 lifecycle | +20/-0 | Hibernation helpers (`setNotRemoved`, `clearTileParent`) + `friend class BotEngine`. `BOT_CAST_STEP_EXTRA_MS` next to `WALK_DIAGONAL_EXTRA_COST`. |
| `src/creatures/monsters/monster.cpp` | O5 perf | +12/-2 | #160: `countsAsSchedulingViewer` - a bot is not a "visible for scheduling" spectator unless it has a cast viewer (real or synthetic), so monsters seen only by bots use the background walk/AI lanes. Targeting and compute relevance (`isPlayerControlledCreature`) still count bots. Re-apply on any rewrite of `observeVisiblePlayerForScheduling` / `addVisiblePlayerSpectator`. |
| `src/creatures/monsters/monster.hpp` | O3 lifecycle | +7/-20 | Public push utilities the engine uses. |
| `src/creatures/npcs/npcs.hpp` | O3 lifecycle | +16/-0 | `getNpcTypes` / `getShopItems` accessors (fidget-drop pool from gold NPC shops). |
| `src/creatures/players/grouping/guild.cpp` | O3 lifecycle | +5/-1 | #435: `Guild::removeMember` does not drop the Guild from `g_game`'s map (`removeGuild`: a synchronous save, then a second Guild object on the next member load) when the departing member is a bot. The engine puts bots on and off `membersOnline` at wake/hibernate (`botGuildOnlineSync`, bot_guild.cpp). Keep the `isBotPlayer()` guard on the `membersOnline.empty()` branch. |
| `src/game/game.hpp` | O3 lifecycle | +13/-0 | Bot method declarations (`restartBotTickLoop`, market helpers). |
| `src/io/functions/iologindata_load_player.cpp` | O3 lifecycle | +22/-3 | Bot load (onlinetime fix #44). |
| `src/io/functions/iologindata_save_player.cpp` | O3 lifecycle | +13/-5 | Bot save tweak; #284 `BotPositionStore::SaveGuard`: a hibernated bot's save leaves posx/posy/posz to the position flush. |
| `src/lua/functions/core/game/game_functions.cpp` | O3 lifecycle | +661/-0 | `loadBotPlayer` + `Game.bot*` (engine control, reload, census). Uses the legacy Player userdata helpers like upstream (#3987 left Player/Creature for a later audit). |
| `src/lua/functions/core/game/game_functions.hpp` | O3 lifecycle | +39/-0 | `loadBotPlayer` + `Game.bot*` (engine control, reload, census). Uses the legacy Player userdata helpers like upstream (#3987 left Player/Creature for a later audit). |
| `src/map/house/house.cpp` | O3 lifecycle | +19/-0 | House claim/reclaim hooks. |
| `src/items/bed.cpp` | O3 lifecycle | +5/-0 | `BedItem::sleep`: a clientless bot returns before the client logout (#27/#102 bed sleep); the engine hibernates the sleeper and keeps it on the bed. Keep the `!client` return inside the walk event. |
| `src/server/network/protocol/protocolstatus.cpp` | O3 lifecycle | +17/-4 | Bot-inclusive online count (XML + binary) plus upstream's `unique` attribute. |
| `src/game/game.cpp` | O3 lifecycle + O5t | +154/-37 | Engine load + `restartBotTickLoop` (single owner of the 100ms BotEngine::tick cycleEvent, explicit `DispatcherLane::WorldCommit`), pre-wake on teleport, `updatePlayersOnline` bot exclusion (on top of #3969's hardened sync; never upstream's DELETE-all shortcut), `checkCreatures` jitter diagnostic, **#464:** `checkCreatures` iterates a swapped-out copy of the bucket and merges same-bucket commits back afterwards (upstream #4030 made `addCreatureCheck` commit synchronously, so an `onAttacking` -> `Monster::changeHealth` -> `setIdle(false)` inside the pass reallocated the vector under `erase_if`; same code upstream), `[CHECKCREATURES_REENTRANT]`, `Game::shutdown` calling `g_dispatcher().shutdown()` first. **#72:** `playerSay` channel case keeps `talkToChannel`'s return and, for a posted public line from a real player, calls `executeCommand("_global", "trade hear <ch> #<id>;<text>")` (bot trade router; next to the #91 party-verb hook). |
| `src/creatures/players/player.cpp` | O3 lifecycle + O7 cast | +464/-90 | HARD. Bot death lifecycle (early-exit before despawn), `canSee` fallback for clientless bots, PZ NPC walk-through, hibernate save-skip (the engine saves bot Players itself since #423: hibernate async when dirty, deactivate, shutdown pool), no-levelup, bot backpack for cameras; `canCastBroadcast` + the `allowPlayerCast` gate in `setCastBroadcasting`/`onThink` (#163); **cast fanout**: 68+ `forwardToCastViewers` sites and the `castViewers.empty()` early-outs. On every upstream rewrite of a `send*`: put the fanout BEFORE any new `!client` return (#3911 lesson) and run the fanout audit (`.work/port1525/bin/fanout_audit.py` style: every M0 fanout site must survive). #160: `countsAsSchedulingViewer()` (read by `monster.cpp`). PvP splash: `doAttacking` asks `IBotEngine::pvpSafeAmmo` before a bot's shot at a player. |
| `src/creatures/players/player.hpp` | O3 lifecycle + O7 cast | +83/-0 | `isBotPlayer`, cast viewer members, bot accessors. Append-only. #160: `countsAsSchedulingViewer()` (read by `monster.cpp`). `hasRealCastViewers()` (read by `Creature::getStepDuration`). |
| `src/lua/functions/creatures/player/player_functions.cpp` | O3 lifecycle + O7 cast | +205/-0 | Bot Lua methods (`setSlotItem`, `castSpell`, `setFightMode`, `isBotPlayer`, cast methods) next to upstream's. |
| `src/lua/functions/creatures/player/player_functions.hpp` | O3 lifecycle + O7 cast | +11/-0 | Bot Lua methods (`setSlotItem`, `castSpell`, `setFightMode`, `isBotPlayer`, cast methods) next to upstream's. |
| `data/libs/systems/blessing.lua` | O4 gameplay | +2/-1 | `playerLoseItemsOnDeath` config switch. |
| `src/creatures/combat/combat.cpp` | O4 gameplay | +1/-1 | No-consume for bots. |
| `src/creatures/combat/spells.cpp` | O4 gameplay | +1/-1 | Bots do not count for the limit of characters outside a protection zone. |
| `src/creatures/combat/spell_cast.cpp` | O4 gameplay | +9/-4 | Bot learn-spell bypass, infinite soul (check and cost) and runes that are not used up. |
| `src/creatures/players/components/wheel/player_wheel.cpp` | O4 gameplay | +19/-3 | #358: `divineEmpowermentStage()` answers stage 1 for a BOT PALADIN at the four Divine Empowerment reads (`checkDivineEmpowerment`, both `onThink` guards, `getMajorStatConditional("Divine Empowerment")`), the twin of the `revelationStageWOD` bot hook that lets it cast. Real players read exactly `getInstant("Divine Empowerment")`/`getStage()` as upstream; `botDivineEmpowerment()` only adds the bot case. Every other spell keeps its own reads. On an upstream rewrite: keep the helper at those reads. |
| `src/creatures/players/grouping/party.cpp` | O4 gameplay | +5/-0 | Fight-tick seed for bots. |
| `src/io/iomarket.cpp` | O4 gameplay | +29/-0 | Bot market hooks. |
| `src/io/iomarket.hpp` | O4 gameplay | +1/-0 | Bot market hooks. |
| `src/items/decay/decay.cpp` | O4 gameplay | +10/-0 | Dwarven-ring decay freeze for bots. |
| `src/items/tile.cpp` | O4 gameplay | +41/-9 | Bot pathing flags (FLAG_IGNOREBLOCKITEM / IGNOREFIELDDAMAGE branches); upstream's Expert PvP field step applies on the plain BLOCKPATH branch. `queryAdd`'s PZ-to-non-PZ `maxPlayersOutsidePZPerAccount` check skips bot players (they share account 65000), mirroring `spells.cpp`; humans on one account are still capped. |
| `src/items/weapons/weapons.cpp` | O4 gameplay | +1/-1 | No weapon charges used up by bots. |
| `src/items/weapons/weapon_attack.cpp` | O4 gameplay | +5/-0 | No ammunition or charges used up and no weapon break for bots. |
| `src/lua/functions/creatures/creature_functions.cpp` | O4 gameplay | +62/-3 | `addHealth` attacker argument (kill attribution) + bot helpers. |
| `src/lua/functions/creatures/creature_functions.hpp` | O4 gameplay | +2/-0 | `addHealth` attacker argument (kill attribution) + bot helpers. |
| `src/map/map.cpp` | O4 gameplay | +13/-1 | Bot A* flags (push items; walk through creatures in PZ) in upstream's per-node `getPathfindingTile` (used by `canWalkTo` and `getPathMatching`), via `getPlayerRaw()`. |
| `data-otservbr-global/scripts/quests/soul_war/eventcallback_on_combat_taint.lua` | O5 perf | +15/-3 | Skip the per-hit kv lookup for bots. |
| `data/scripts/globalevents/update_guild_war_status.lua` | O5 perf | +5/-1 | Async guild-war status UPDATE. |
| `src/creatures/players/imbuements/imbuements.cpp` | O5 perf | +15/-0 | Bot imbuement decay-scan skip. |
| `src/game/scheduling/save_manager.cpp` | O5 perf | +26/-2 | Bots always async-save; hibernate save-skip; bots always refresh `loginPosition` in `saveAll` (#3903 made a temple position sticky until logout, and bots never log out). |
| `src/lib/logging/log_with_spd_log.cpp` | O5 perf | +16/-0 | Async spdlog (flush_on warn + flush_every 3s) with upstream's timestamp format. |
| `src/lua/functions/core/libs/db_functions.cpp` | O5 perf | +70/-0 | `db.asyncQuery` Lua binding. |
| `src/lua/functions/core/libs/db_functions.hpp` | O5 perf | +2/-0 | `db.asyncQuery` Lua binding. |
| `src/database/database.cpp` | O5 perf + O5t | +93/-0 | `db.asyncQuery` support + sync-DB timer (DB_SYNC_SLOW, DbDispatcherStats) next to upstream's query helpers. |
| `src/database/database.hpp` | O5 perf + O5t | +10/-0 | `db.asyncQuery` support + sync-DB timer (DB_SYNC_SLOW, DbDispatcherStats) next to upstream's query helpers. |
| `src/game/scheduling/dispatcher.cpp` | O5t telemetry + O5 perf | +207/-4 | RETAINED (user directive): CYCLE_SLOW / CYCLE_GAP / DISP_SLOW / ASYNC_WAIT / DISP_RATES / DB_SYNC drain, re-instrumented on upstream's lane loop (#4023/#4030). Also the +4 thread-task reserve (BotDatabaseTasks), `isOnDispatcherThread`, `friend Game`, and the shutdown guard in `executeScheduledTask`. **Per-task globals are written on the dispatcher thread only** (`executeTask` checks `isOnDispatcherThread()`): upstream's parallel lanes run `executeTask` on pool workers concurrently, and unguarded `std::string` assigns corrupted the heap (P5 #160 SEGVs). Never patch hunks: take upstream's loop and re-instrument. **#160 scheduling:** `executeBarrierLane` runs the background `MonsterAI` lane inline on the dispatcher thread (single-partition path, still BarrierParallel context); visible lanes keep upstream's fork-join. Pairs with `monster.cpp` `countsAsSchedulingViewer`. |
| `src/game/scheduling/dispatcher.hpp` | O5t telemetry | +22/-1 | RETAINED (user directive): CYCLE_SLOW / CYCLE_GAP / DISP_SLOW / ASYNC_WAIT / DISP_RATES / DB_SYNC drain, re-instrumented on upstream's lane loop (#4023/#4030). Also the +4 thread-task reserve (BotDatabaseTasks), `isOnDispatcherThread`, `friend Game`, and the shutdown guard in `executeScheduledTask`. Never patch hunks: take upstream's loop and re-instrument. |
| `src/lua/global/globalevent.cpp` | O5t telemetry | +12/-1 | Globalevent timing. |
| `src/server/network/protocol/protocolgame.cpp` | O7 cast (bot camera) | +573/-6 | HARD. Bot camera (#153, cast C1): `routeViewerLogin` (a bot, or `@cast` with `allowPlayerCast` (#163) -> `botCameraLogin`, a human `@livestream` -> upstream's `castViewerLogin`), placed AFTER upstream's login-layout parse; 15.25 `sendCastViewerInit` + the `botCameraUpstreamBootstrap` A/B arm; viewer input gate, operator `/cavebot`, `/lagmark`, Cast Chat 0x50; `release()` / `writeToOutputBuffer` / `parseSay` hooks next to upstream's livestream. Upstream's livestream code stays untouched. **Upstream livestream fix (P5 #160 V8):** `sendLivestreamViewerAppear` copies the viewer's known-creature set into the caster's protocol after the viewer bootstrap, so the byte-mirrored stream never sends a creature as "known" that this viewer never received (OTClient dropped the viewer). Same bug at the pin. **#215:** a bot camera gets the monk Virtue entry of 0xC1 alone in its own network message (`writeIsolatedToOutputBuffer`): the June-2026 Redemption client misreads its official 15.25 layout and drops the rest of the message, which desynced the camera's creatures. |
| `src/server/network/protocol/protocolgame.hpp` | O7 cast (bot camera) | +23/-0 | HARD. Bot camera (#153, cast C1): `routeViewerLogin` (a bot, or `@cast` with `allowPlayerCast` (#163) -> `botCameraLogin`, a human `@livestream` -> upstream's `castViewerLogin`), placed AFTER upstream's login-layout parse; 15.25 `sendCastViewerInit` + the `botCameraUpstreamBootstrap` A/B arm; viewer input gate, operator `/cavebot`, `/lagmark`, Cast Chat 0x50; `release()` / `writeToOutputBuffer` / `parseSay` hooks next to upstream's livestream. Upstream's livestream code stays untouched. |
| `src/server/network/protocol/protocollogin.cpp` | O7 cast (bot camera) | +103/-31 | `@cast` -> the bot camera list (humans on our `/cast` only with `allowPlayerCast`, #163); `@livestream` -> upstream's list plus the active bots. One list format (upstream's livestream one). |
| `src/server/network/protocol/protocollogin.hpp` | O7 cast (bot camera) | +3/-0 | `@cast` -> the bot camera list; `@livestream` -> upstream's list plus the active bots. One list format (upstream's livestream one). |
| `src/utils/const.hpp` | O7 cast (bot camera) | +4/-0 | `CHANNEL_CAST = 0x50` + `static_assert` that it differs from `CHANNEL_LIVESTREAM`. |
| `data/scripts/creaturescripts/player/death.lua` | O7 cast | +5/-0 | Human cast cleanup on death / logout (stays: stopping is allowed whatever `allowPlayerCast` says, #163). |
| `data/scripts/creaturescripts/player/logout.lua` | O7 cast | +6/-0 | Human cast cleanup on death / logout (stays: stopping is allowed whatever `allowPlayerCast` says, #163). |
| `data-otservbr-global/migrations/50.lua` | O8 db | +2/-2 | Charm columns INT UNSIGNED (ours). |
| `schema.sql` | O8 db | +19/-19 | Ours: onlinetime BIGINT, charm counters INT UNSIGNED, `cast_broadcasters`, no sample accounts (they come from database/bots). Take upstream's `db_version` and new tables. |
| `data-otservbr-global/scripts/actions/other/fishing.lua` | O6 bot-data | +11/-2 | Bot infinite worms. |
| `data-otservbr-global/scripts/globalevents/others/check_mount.lua` | O6 bot-data | +4/-0 | Skip bots in the mount check. |
| `data-otservbr-global/scripts/movements/teleport/shrine_entrance.lua` | O6 bot-data | +1/-1 | Bots ignore the shrine level gate. |
| `data-otservbr-global/scripts/quests/in_service_of_yalahar/movements_quara_vortex.lua` | O6 bot-data | +2/-1 | #328/#329: bots bypass the diving-helmet requirement (`isBotPlayer() or`). |
| `data-otservbr-global/scripts/quests/the_dream_courts_quest/actions_questDoors.lua` | O6 bot-data | +6/-3 | #353: bots bypass the quest-storage checks of the aid 23101 doors (Lock, Open/Close, default branches; `isBot or`). Tomb/Medusa unchanged (never refuse). No level gate in the script. |
| `data-otservbr-global/scripts/quests/the_inquisition_quest/actions_ungreez_door.lua` | O6 bot-data | +2/-1 | #328/#329: bots bypass the Questline==18 check of the Ungreez door. |
| `data-otservbr-global/scripts/quests/the_new_frontier/movement_minotaur_boss.lua` | O6 bot-data | +8/-1 | #328/#329: bots bypass the Questline==17 arena check (occupied check stays) and get the success teleport without storage writes. |
| `data/XML/groups.xml` | O6 bot-data | +44/-0 | Group 7 `bot`. |
| `data/global.lua` | O6 bot-data + O4 gameplay | +12/-2 | `BotPlayers` global. `PARTY_PROTECTION` / `ADVANCED_SECURE_MODE` off only for an explicit `retro-pvp` world: upstream #4033 made `"pvp"` a retro alias, which dropped party protection + secure-mode area protection on our `"pvp"` world (2026-11-23; the bot AoE bystander guard mirrors these rules via `Combat::canDoCombat`). Re-apply after any upstream edit of the two lines. |
| `data/scripts/actions/doors/key_door.lua` | O6 bot-data | +26/-2 | Bots open doors without keys / level / quest checks. |
| `data/scripts/actions/doors/level_door.lua` | O6 bot-data | +5/-2 | Bots open doors without keys / level / quest checks. |
| `data/scripts/actions/doors/quest_door.lua` | O6 bot-data | +5/-2 | Bots open doors without keys / level / quest checks. |
| `data/scripts/actions/items/foods.lua` | O6 bot-data | +5/-0 | Bots eat / drink from an infinite supply. |
| `data/scripts/actions/items/potions.lua` | O6 bot-data | +8/-0 | Bots eat / drink from an infinite supply. |
| `data/scripts/eventcallbacks/player/on_kill_taskboard.lua` | O6 bot-data | +20/-1 | Bots skip the task-board kill hook; a monster type with raceId 0 returns early (logged once per type) instead of making `isMonsterBestiaryUnlocked(0)` report "Monster race id not exists" on every kill. **Candidate upstream report**: the raceId-0 guard also affects humans on stock upstream (P5 #160). |
| `data/scripts/eventcallbacks/player/on_look.lua` | O6 bot-data | +20/-0 | Bot status in look text. |
| `data/scripts/globalevents/server_initialization.lua` | O6 bot-data | +4/-0 | Truncate `bot_active_players` at boot. |
| `data/scripts/lib/register_spells.lua` | O6 bot-data | +4/-1 | Bots conjure without blank runes. |
| `data/scripts/movements/closing_door.lua` | O6 bot-data | +10/-0 | Bots pass the step-in check of a quest script's door on a level-door item (aid 23101, the Dream Courts Seven Keys doors, items 30033-30036 in `LevelDoorTable`); `[QUEST_DOOR_BYPASS] stepin` line. Real players unchanged. Pairs with `botnav::isQuestAidOnLevelDoor`. |
| `data-otservbr-global/scripts/movements/teleport/turtles.lua` | O6 bot-data | +15/-6 | The Meriana sea turtle (32340,32537,7) has no uid in the map, so it is bound by position. Not in `startup/tables/tile.lua`: World mode ignores that table and Mixed mode refuses to start when it changed. |
| `data-otservbr-global/scripts/creaturescripts/customs/freequests.lua` | O6 bot-data | +5/-0 | #475: exports the quest table as global `FreeQuestAccessTable` so the GOD `/questaccess` grant reuses it. No behaviour change for players. |
| `data-otservbr-global/scripts/quests/rotten_blood_quest/actions_entrances.lua` | O6 bot-data | +5/-3 | #475: bots bypass the quest-access (`access < 5`), boss-cooldown and taint (`taints < 4`) checks of the entrances (`not player:isBotPlayer() and`); level gate stays. |
| `data-otservbr-global/scripts/quests/rotten_blood_quest/movements_blood_entrance.lua` | O6 bot-data | +2/-1 | #475: bots bypass the quest-access check (`access < 4`); level gate stays. |
| `data-otservbr-global/scripts/quests/soul_war/moveevent-claustrophobic-inferno-raid.lua` | O6 bot-data | +26/-0 | #490: a bot-only passage tile per Claustrophobic Inferno raid room puts a bot on the raid's `exitPosition` (where the zone kick puts survivors), so bots pass the raids; mirrored in `tools/botnavsim/step_tp.py`. |
| `data-otservbr-global/scripts/quests/soul_war/moveevent-soul_war_entrances.lua` | O6 bot-data | +6/-3 | #475: bots bypass `teleport-access`, the mini-boss count (`soulWarCount < 5`) and the phantom-kill count (`killCount < 20`); level gate stays. |
| `data-otservbr-global/scripts/quests/soul_war/moveevent-teleport_entrance_reward.lua` | O6 bot-data | +2/-2 | #475: bots bypass the `goshnar's-megalomania-killed` check of the reward teleport. |
| `data-otservbr-global/scripts/quests/soul_war/soul_war_mechanics.lua` | O6 bot-data | +2/-1 | #475: bots bypass the pulsating-energy floor-access check (furious-crater fog portals). |
| `.github/workflows/autofix-ci.yml` | F-CI | +2/-1 | Root job guarded with `github.repository == 'opentibiabr/canary' && (...)` (#157). On conflict: take upstream's job, re-wrap its `if:`. |
| `.github/workflows/copilot-issue-fix.yml` | F-CI | +2/-1 | Root job guarded with `github.repository == 'opentibiabr/canary' && (...)` (#157). On conflict: take upstream's job, re-wrap its `if:`. |
| `.github/workflows/cron-stale.yml` | F-CI | +4/-1 | Root job guarded with `github.repository == 'opentibiabr/canary' && (...)` (#157). On conflict: take upstream's job, re-wrap its `if:`. |
| `.github/workflows/release.yml` | F-CI | +2/-1 | Root job guarded with `github.repository == 'opentibiabr/canary' && (...)` (#157). On conflict: take upstream's job, re-wrap its `if:`. |
| `.github/workflows/sync-release-tag.yml` | F-CI | +2/-1 | Root job guarded with `github.repository == 'opentibiabr/canary' && (...)` (#157). On conflict: take upstream's job, re-wrap its `if:`. |
| `.github/workflows/update_vcpkg_baseline.yml` | F-CI | +2/-1 | Root job guarded with `github.repository == 'opentibiabr/canary' && (...)` (#157). On conflict: take upstream's job, re-wrap its `if:`. |
| `.github/workflows/reusable-build-windows.yml` | O9 windows | +8/-1 | CMake-only matrix (the vcxproj `Solution` arm has no bot files and is dead). Take upstream's runner/cache changes. |
| `LICENSE` | docs | +57/-0 | Fork notice above the GPL text. |
| `README.md` | docs | +381/-95 | Ours (the fork's README). On conflict: `git checkout --ours`. |
| `tests/README.md` | docs | +9/-0 | "Lua script tests" section for `tests/lua/` (standalone `test_bot_startup.lua`). Keep both on conflict. |
| `.gitattributes` | repo | +26/-0 | Narrow eol rules for authored CSV / cfg / botperf scripts, after upstream's rules. Keep both. |
| `.gitignore` | repo | +81/-1 | Our ignore block (tools/, runs/, secrets). Keep both. |
| `.dockerignore` | repo | +5/-0 | Keeps `.secrets/`, `.claude/secrets.local*` and `.work/` out of the docker build context (the build stage copies the whole tree). Keep both. |
| `docker/.env.dist` | repo | +1/-1 | Default map download = our 15.40 map (upstream: its own release). |
| `docker/DOCKER.md` | repo | +1/-1 | Default map download = our 15.40 map (upstream: its own release). |
| `docker/data/start.sh` | repo | +1/-1 | Default map download = our 15.40 map (upstream: its own release). |
| `docker/docker-compose.yml` | repo | +2/-2 | Default map download = our 15.40 map (upstream: its own release). |

## Modified upstream files since the 15.32 sync

Lines vs `83be54080`. The note is what the fork's commits on that file did, newest first.

| File | +/- | What we changed |
|---|---|---|
| `data-canary/scripts/actions/tools/fishing.lua` | +3/-0 | feat(events): tools, potions, food and boss rewards know the seasonal events |
| `data-otservbr-global/lib/core/storages.lua` | +9/-0 | fix(imbuements): powerful imbuements unlock when their boss dies; feat(events): Flower Month and the Thawing world change |
| `data-otservbr-global/lib/core/world_quest_reward.lua` | +16/-1 | fix(quests): the Nightmare Teddy chest opens after all six Terrorsleeps |
| `data-otservbr-global/lib/others/load.lua` | +1/-0 | feat(events): AnnualEvents helpers and the /event command |
| `data-otservbr-global/lib/quests/quest.lua` | +2/-0 | fix(dream-courts): rotate the Dream Scar champion at every server save; feat(oramond): decide the Rathleton magistrate topics by player votes |
| `data-otservbr-global/lib/quests/soul_war.lua` | +30/-0 | fix(soul-war): Splinters of Madness go through all their stages |
| `data-otservbr-global/monster/amphibics/makara.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/aquatics/deepling_worker.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/aquatics/quara_looter.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/birds/headpecker.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/birds/jungle_moa.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/birds/marsh_stalker.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/bosses/chikhaton.lua` | +6/-3 | fix(events): Chikhaton's official strength, Pinata Dragons can be broken and drop loot |
| `data-otservbr-global/monster/constructs/enraged_crystal_golem.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/constructs/glooth_golem.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/constructs/goggle_cake.lua` | +7/-7 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/constructs/infected_weeper.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/constructs/magma_crawler.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/constructs/metal_gargoyle.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/constructs/rustheap_golem.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/constructs/sandstone_scorpion.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/constructs/shrieking_cry-stal.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/constructs/stone_devourer.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/constructs/war_golem.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/demons/askarak_demon.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/demons/askarak_lord.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/demons/dark_torturer.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/demons/fury.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/demons/shaburak_demon.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/dragons/dragolisk.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/dragons/dragon_lord_hatchling.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/dragons/draken_elite.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/dragons/frost_dragon.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/dragons/frost_dragon_hatchling.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/dragons/mega_dragon.lua` | +4/-4 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/dragons/war_dragon.lua` | +3/-3 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/elementals/cliff_strider.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/elementals/foam_stalker.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/elementals/high_voltage_elemental.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/elementals/ironblight.lua` | +3/-3 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/elementals/knowledge_elemental.lua` | +3/-3 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/elementals/massive_energy_elemental.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/elementals/sulphur_spouter.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/event_creatures/pinata_dragon.lua` | +32/-10 | fix(events): Chikhaton's official strength, Pinata Dragons can be broken and drop loot |
| `data-otservbr-global/monster/extra_dimensional/mitmah_seer.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/extra_dimensional/yielothax.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/fey/dryad.lua` | +17/-4 | feat(events): Flower Month and the Thawing world change |
| `data-otservbr-global/monster/fey/fruit_drop.lua` | +7/-7 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/fey/nymph.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/fey/pixie.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/fey/twisted_pooka.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/giants/frost_giantess.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/giants/hulking_prehemoth.lua` | +5/-5 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/giants/ogre_savage.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/corym_skirmisher.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/elf_overseer.lua` | +3/-3 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/execowtioner.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/insane_siren.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/lost_berserker.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/lost_exile.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/lost_husher.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/lost_thrower.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/minotaur_amazon.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/minotaur_hunter.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/mooh'tah_warrior.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/moohtant.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humanoids/twisted_shaper.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/bandit.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/barbarian_skullhunter.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/blood_priest.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/cobra_assassin.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/cobra_vizier.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/feverish_citizen.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/infernalist.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/nomad.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/nomad_blue.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/nomad_female.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/renegade_knight.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/usurper_warlock.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/vicious_squire.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/vile_grandmaster.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/humans/warlock.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/lycanthropes/feral_werecrocodile.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/lycanthropes/werefox.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/lycanthropes/werelion.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/lycanthropes/werelioness.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/lycanthropes/white_weretiger.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/animated_feather.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/arachnophobica.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/bog_raider.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/bonelord.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/choking_fear.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/crypt_warden.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/crystalcrusher.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/cursed_book.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/elder_bonelord.lua` | +6/-6 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/energetic_book.lua` | +3/-3 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/energuardian_of_tales.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/feral_sphinx.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/frazzlemaw.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/green_djinn.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/icecold_book.lua` | +3/-3 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/lamassu.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/manticore.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/marid.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/phantasm.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/rage_squid.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/retching_horror.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/rorc.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/shock_head.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/silencer.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/sphinx.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/squid_warden.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/terrorsleep.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/magicals/thanatursus.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/boar.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/dog.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/fox.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/gore_horn.lua` | +5/-5 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/gorerilla.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/lion.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/mutated_bat.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/mutated_tiger.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/nighthunter.lua` | +3/-3 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/sabretooth.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/stone_rhino.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/water_buffalo.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/white_tiger.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/mammals/wild_horse.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/plants/rootthing_amber_shaper.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/plants/rootthing_bug_tracker.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/plants/rootthing_nutshell.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/plants/stalking_stalk.lua` | +3/-3 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/plants/wilting_leaf_golem.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/quests/soul_war/normal_monsters/megalomania_room/greater_splinter_of_madness.lua` | +2/-7 | fix(soul-war): Splinters of Madness go through all their stages |
| `data-otservbr-global/monster/quests/soul_war/normal_monsters/megalomania_room/lesser_splinter_of_madness.lua` | +2/-7 | fix(soul-war): Splinters of Madness go through all their stages |
| `data-otservbr-global/monster/quests/soul_war/normal_monsters/megalomania_room/mighty_splinter_of_madness.lua` | +2/-13 | fix(soul-war): Splinters of Madness go through all their stages |
| `data-otservbr-global/monster/reptiles/adult_goanna.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/boar_man.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/carnivostrich.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/crape_man.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/emerald_tortoise.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/liodile.lua` | +4/-4 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/lizard_chosen.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/lizard_sentinel.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/lizard_templar.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/mantosaurus.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/mercurial_menace.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/naga_archer.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/naga_warrior.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/noxious_ripptor.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/seacrest_serpent.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/two-headed_turtle.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/reptiles/young_goanna.lua` | +3/-3 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/undeads/cursed_ape.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/undeads/flimsy_lost_soul.lua` | +2/-2 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/undeads/iks_aucar.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/undeads/iks_chuka.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/undeads/iks_pututu.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/undeads/pirate_skeleton.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/undeads/ripper_spectre.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/undeads/undead_dragon.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/undeads/undead_elite_gladiator.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/afflicted_strider.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/ancient_scarab.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/deepworm.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/emerald_damselfly.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/insect_swarm.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/lancer_beetle.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/spidris_elite.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/sulphider.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/tremendous_tyrant.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/undertaker.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/varnished_diremaw.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/wailing_widow.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/monster/vermins/wiggler.lua` | +1/-1 | fix(monsters): combat values against the official numbers |
| `data-otservbr-global/npc/a_beautiful_girl.lua` | +45/-0 | feat(events): Valentine, Masquerade, Hot Cuisine and the event dialogues of the NPCs |
| `data-otservbr-global/npc/chondur.lua` | +4/-4 | fix(npc): check all items of a quest turn-in before taking any of them |
| `data-otservbr-global/npc/flora.lua` | +28/-6 | feat(oramond): decide the Rathleton magistrate topics by player votes |
| `data-otservbr-global/npc/frosty.lua` | +94/-73 | feat(events): Valentine, Masquerade, Hot Cuisine and the event dialogues of the NPCs |
| `data-otservbr-global/npc/jean_pierre.lua` | +6/-13 | feat(events): Valentine, Masquerade, Hot Cuisine and the event dialogues of the NPCs |
| `data-otservbr-global/npc/lucius.lua` | +105/-0 | feat(events): Valentine, Masquerade, Hot Cuisine and the event dialogues of the NPCs |
| `data-otservbr-global/npc/marvin.lua` | +153/-20 | feat(oramond): decide the Rathleton magistrate topics by player votes |
| `data-otservbr-global/npc/percybald.lua` | +3/-3 | fix(npc): check all items of a quest turn-in before taking any of them |
| `data-otservbr-global/npc/rashid.lua` | +9/-7 | fix(rashid): change his day at the server save, not at midnight |
| `data-otservbr-global/npc/rashid_custom.lua` | +9/-7 | fix(rashid): change his day at the server save, not at midnight |
| `data-otservbr-global/npc/rosemarie.lua` | +77/-11 | feat(events): Flower Month and the Thawing world change |
| `data-otservbr-global/npc/ruprecht.lua` | +6/-6 | feat(events): Christmas, Halloween and the April Month of Pranks |
| `data-otservbr-global/npc/santa_claus.lua` | +37/-8 | feat(events): Valentine, Masquerade, Hot Cuisine and the event dialogues of the NPCs |
| `data-otservbr-global/npc/stan.lua` | +3/-1 | feat(events): Valentine, Masquerade, Hot Cuisine and the event dialogues of the NPCs |
| `data-otservbr-global/npc/tamoril.lua` | +2/-8 | feat(events): Valentine, Masquerade, Hot Cuisine and the event dialogues of the NPCs |
| `data-otservbr-global/npc/towncryer.lua` | +1/-0 | feat(events): Flower Month and the Thawing world change |
| `data-otservbr-global/npc/valentina.lua` | +33/-0 | feat(events): Valentine, Masquerade, Hot Cuisine and the event dialogues of the NPCs |
| `data-otservbr-global/npc/vincent.lua` | +5/-0 | fix(npc): Vincent sells the storm arrows |
| `data-otservbr-global/scripts/actions/other/fluids.lua` | +3/-0 | feat(events): tools, potions, food and boss rewards know the seasonal events |
| `data-otservbr-global/scripts/actions/other/world_board.lua` | +4/-0 | feat(events): Flower Month and the Thawing world change |
| `data-otservbr-global/scripts/actions/tools/hammer.lua` | +3/-0 | feat(events): tools, potions, food and boss rewards know the seasonal events |
| `data-otservbr-global/scripts/actions/tools/skinning.lua` | +3/-0 | feat(events): tools, potions, food and boss rewards know the seasonal events |
| `data-otservbr-global/scripts/custom/ambient_sounds.lua` | +85/-85 | feat(areas): area music and city ambience on the world area index |
| `data-otservbr-global/scripts/globalevents/others/raids_schedule.lua` | +0/-3 | feat(events): Christmas, Halloween and the April Month of Pranks |
| `data-otservbr-global/scripts/globalevents/spawn/rashid.lua` | +7/-4 | fix(rashid): change his day at the server save, not at midnight |
| `data-otservbr-global/scripts/movements/oramond/voting_oramond.lua` | +9/-11 | feat(oramond): decide the Rathleton magistrate topics by player votes |
| `data-otservbr-global/scripts/quests/dangerous_depth/actions_warzone_crystals.lua` | +2/-2 | fix(quests): the crystals of warzones 4 to 6 give their fragments |
| `data-otservbr-global/scripts/quests/ferumbras_ascension/creaturescripts_ferumbras_mortal_shell_death.lua` | +3/-1 | fix(quests): Ferumbras Ascension deaths without a killer raise no error |
| `data-otservbr-global/scripts/quests/ferumbras_ascension/creaturescripts_rift_invader_death.lua` | +4/-2 | fix(quests): Ferumbras Ascension deaths without a killer raise no error |
| `data-otservbr-global/scripts/quests/forgotten_knowledge/creaturescripts_bosses_kill.lua` | +10/-9 | fix(imbuements): powerful imbuements unlock when their boss dies |
| `data-otservbr-global/scripts/quests/grimvale/globalevents_grimvale_feroxa.lua` | +6/-3 | feat(events): Chyllfroest, the First Dragon and the full moon follow the event schedule |
| `data-otservbr-global/scripts/quests/the_dream_courts_quest/actions_dreamscarLevers.lua` | +3/-12 | fix(dream-courts): rotate the Dream Scar champion at every server save |
| `data-otservbr-global/scripts/quests/the_dream_courts_quest/globalevents_the_dream_courts.lua` | +3/-19 | fix(dream-courts): rotate the Dream Scar champion at every server save |
| `data-otservbr-global/scripts/quests/the_dream_courts_quest/movements_acessTeleports.lua` | +6/-47 | fix(dream-courts): rotate the Dream Scar champion at every server save |
| `data-otservbr-global/scripts/quests/the_first_dragon/movements_last_teleport.lua` | +5/-8 | feat(events): Chyllfroest, the First Dragon and the full moon follow the event schedule |
| `data-otservbr-global/scripts/quests/tinder_box_quest_chyllfroest/actions_reward.lua` | +6/-2 | feat(events): Chyllfroest, the First Dragon and the full moon follow the event schedule |
| `data-otservbr-global/scripts/quests/tinder_box_quest_chyllfroest/actions_ursagrodon.lua` | +6/-2 | feat(events): Chyllfroest, the First Dragon and the full moon follow the event schedule |
| `data-otservbr-global/scripts/quests/tinder_box_quest_chyllfroest/movements_prohibit_entry.lua` | +9/-3 | feat(events): Chyllfroest, the First Dragon and the full moon follow the event schedule |
| `data-otservbr-global/scripts/world_changes/fury_gates.lua` | +9/-0 | feat(events): Chyllfroest, the First Dragon and the full moon follow the event schedule |
| `data-otservbr-global/scripts/world_changes/grimvale_respawn_event.lua` | +6/-2 | feat(events): Chyllfroest, the First Dragon and the full moon follow the event schedule |
| `data-otservbr-global/scripts/world_changes/oriental_trader.lua` | +1/-1 | feat(events): Chyllfroest, the First Dragon and the full moon follow the event schedule |
| `data-otservbr-global/world/otservbr-monster.xml` | +0/-508 | feat(events): Flower Month and the Thawing world change; feat(events): Winterlight Solstice with the Percht Queen; event NPCs leave the all-year spawns |
| `data-otservbr-global/world/otservbr-npc.xml` | +0/-30 | feat(events): Winterlight Solstice with the Percht Queen; event NPCs leave the all-year spawns |
| `data/items/items.xml` | +424/-26 | test: the script tests know the bot features; the two new wands have no mana value; feat(quests): A Piece of Cake; feat(events): Christmas, Halloween and the April Month of Pranks |
| `data/json/eventscheduler/README.md` | +31/-3 | feat(events): event schedule without years, event status for scripts, client calendar |
| `data/json/eventscheduler/events.json` | +652/-0 | feat(events): event schedule without years, event status for scripts, client calendar |
| `data/libs/functions/functions.lua` | +21/-0 | feat(events): foods, potions, costume bags, reward filter and raid days the events need; Protocol 15.25: the bot server on upstream canary 666a60f6f; Canary Bots with Cast — bot players + cast spectator system |
| `data/libs/systems/load.lua` | +1/-0 | feat(events): event schedule without years, event status for scripts, client calendar |
| `data/libs/systems/raids.lua` | +3/-2 | feat(events): foods, potions, costume bags, reward filter and raid days the events need |
| `data/modules/scripts/daily_reward/daily_reward.lua` | +34/-12 | feat(daily-reward): event multiplier, and a joker for every month missed offline |
| `data/modules/scripts/taskboard/settings.lua` | +2/-13 | fix(tasks): weekly deliveries ask for the items and amounts of the official game |
| `data/modules/scripts/taskboard/taskboard.lua` | +1/-0 | fix(tasks): weekly deliveries ask for the items and amounts of the official game |
| `data/npclib/npc.lua` | +16/-0 | feat(events): foods, potions, costume bags, reward filter and raid days the events need |
| `data/scripts/actions/items/costume_bags.lua` | +2/-1 | feat(events): foods, potions, costume bags, reward filter and raid days the events need |
| `data/scripts/actions/objects/offline_training_book.lua` | +10/-2 | fix: large books show their own text, not the offline training guide |
| `data/scripts/creaturescripts/player/login.lua` | +5/-0 | feat(quests): A Piece of Cake |
| `data/scripts/eventcallbacks/creature/on_target_combat.lua` | +2/-1 | Skull rule: secure mode does not protect a skulled player. |
| `data/scripts/eventcallbacks/player/on_look_in_battle_list.lua` | +6/-0 | fix(look): one battle list script, with the bot status for gamemasters; fix(scripts): one look event for the battle list, and only the cake quest's own extraction spots |
| `data/scripts/runes/light_stone_shower.lua` | +1/-1 | fix(spells): two spells and three runes had the number of another spell |
| `data/scripts/runes/lightest_magic_missile.lua` | +1/-1 | fix(spells): two spells and three runes had the number of another spell |
| `data/scripts/runes/lightest_missile.lua` | +1/-1 | fix(spells): two spells and three runes had the number of another spell |
| `data/scripts/spells/attack/ice_burst.lua` | +1/-1 | fix(spells): give eight spells and runes their own ids |
| `data/scripts/spells/attack/mud_attack.lua` | +1/-1 | fix(spells): two spells and three runes had the number of another spell |
| `data/scripts/spells/attack/terra_burst.lua` | +1/-1 | fix(spells): give eight spells and runes their own ids |
| `data/scripts/spells/healing/bruise_bane.lua` | +1/-1 | fix(spells): two spells and three runes had the number of another spell |
| `data/scripts/systems/reward_chest.lua` | +7/-0 | feat(events): foods, potions, costume bags, reward filter and raid days the events need |
| `data/scripts/talkactions/gm/ban.lua` | +2/-2 | feat(playerbots): the newer bot scripts, hunts, starter island residents, votes and tests |
| `data/scripts/talkactions/god/ip_ban.lua` | +1/-1 | feat(playerbots): the newer bot scripts, hunts, starter island residents, votes and tests |
| `src/canary_server.cpp` | +7/-2 | feat(server): commands in the server window and a log level of its own for the playerbots |
| `src/creatures/players/components/player_title.cpp` | +2/-1 | feat(titles): Hero of Bounac can be earned |
| `src/creatures/players/components/weapon_proficiency.cpp` | +10/-0 | fix(proficiency): influenced creatures give experience per stack |
| `src/creatures/players/components/weapon_proficiency.hpp` | +2/-0 | fix(proficiency): influenced creatures give experience per stack |
| `src/creatures/players/grouping/party.hpp` | +1/-1 | fix(quickloot): report the looted count, not what stayed in the corpse |
| `src/game/scheduling/events_scheduler.cpp` | +603/-128 | feat(events): event schedule without years, event status for scripts, client calendar |
| `src/game/scheduling/events_scheduler.hpp` | +100/-7 | feat(events): event schedule without years, event status for scripts, client calendar |
| `src/io/io_bosstiary.cpp` | +10/-5 | fix(boosted): change the boosted creature and boss at the server save; fix(bosstiary): a kill that crosses two stages gives the points of both |
| `src/io/iologindata.cpp` | +3/-1 | fix(database): a save is written completely or not at all |
| `src/items/functions/item/item_parse.cpp` | +2/-8 | fix: six small faults; feat(items): wands and weapons can have physical damage |
| `src/items/item.cpp` | +5/-0 | feat(playerbots): what the newer bot features need from the server; fix(items): do not touch the decay list while the Lua state closes |
| `src/items/tile.hpp` | +3/-0 | fix(events): bot pathfinding routes around the live Fury Gate; stray-out rate-limited |
| `src/kv/kv.cpp` | +14/-0 | feat(kv): save one key at once (kv.persist) |
| `src/kv/kv.hpp` | +11/-0 | feat(kv): save one key at once (kv.persist) |
| `src/kv/kv_sql.cpp` | +2/-3 | fix(database): a save is written completely or not at all |
| `src/lib/CMakeLists.txt` | +2/-0 | build: the log files belong to the private sources; feat(server): commands in the server window and a log level of its own for the playerbots |
| `src/lib/logging/log_with_spd_log.hpp` | +12/-0 | feat(server): commands in the server window and a log level of its own for the playerbots |
| `src/lib/thread/thread_pool.cpp` | +2/-0 | feat(server): commands in the server window and a log level of its own for the playerbots; fix(shutdown): wait for running tasks before destroying the thread pool |
| `src/lib/thread/thread_pool.hpp` | +1/-2 | fix(threads): two new threads can no longer get the same id |
| `src/lua/functions/core/game/global_functions.cpp` | +21/-0 | feat(server): commands in the server window and a log level of its own for the playerbots |
| `src/lua/functions/core/game/global_functions.hpp` | +1/-0 | feat(server): commands in the server window and a log level of its own for the playerbots |
| `src/lua/functions/core/libs/kv_functions.cpp` | +14/-0 | feat(kv): save one key at once (kv.persist) |
| `src/lua/functions/core/libs/kv_functions.hpp` | +1/-0 | feat(kv): save one key at once (kv.persist) |
| `src/lua/functions/core/libs/logger_functions.cpp` | +79/-0 | feat(server): commands in the server window and a log level of its own for the playerbots |
| `src/lua/functions/core/libs/logger_functions.hpp` | +10/-0 | feat(server): commands in the server window and a log level of its own for the playerbots |
| `src/lua/functions/creatures/monster/monster_type_functions.cpp` | +2/-2 | fix: six small faults |
| `src/lua/functions/creatures/npc/npc_type_functions.cpp` | +2/-2 | fix: six small faults |
| `src/lua/functions/events/events_scheduler_functions.cpp` | +140/-0 | feat(events): event schedule without years, event status for scripts, client calendar |
| `src/lua/functions/events/events_scheduler_functions.hpp` | +10/-0 | feat(events): event schedule without years, event status for scripts, client calendar |
| `src/lua/functions/items/weapon_functions.cpp` | +6/-2 | feat(items): wands and weapons can have physical damage |
| `src/lua/global/global_event_scheduler.cpp` | +8/-1 | changed in a merge; see `git diff` |
| `src/lua/scripts/lua_environment.cpp` | +60/-0 | feat(playerbots): what the newer bot features need from the server |
| `src/lua/scripts/lua_environment.hpp` | +22/-0 | feat(playerbots): what the newer bot features need from the server |
| `src/map/mapcache.cpp` | +9/-3 | fix(map): two threads can no longer build the same tile |
| `src/map/spectators.cpp` | +6/-0 | fix(spectators): drop the cached lists when the range grows |
| `src/map/utils/mapsector.hpp` | +10/-0 | fix(map): two threads can no longer build the same tile |
| `src/server/CMakeLists.txt` | +1/-0 | feat(server): commands in the server window and a log level of its own for the playerbots |
| `src/server/network/protocol/protocol.cpp` | +3/-1 | feat(telemetry): how busy the server is, how late steps are answered, what a slow bot call did |
| `src/server/network/protocol/protocol.hpp` | +3/-0 | feat(telemetry): how busy the server is, how late steps are answered, what a slow bot call did |
| `src/server/network/webhook/webhook.cpp` | +28/-11 | fix(webhook): a message is sent once and a refused one leaves the queue |
| `src/server/network/webhook/webhook.hpp` | +3/-0 | fix(webhook): a message is sent once and a refused one leaves the queue |
| `src/utils/tools.cpp` | +17/-0 | fix(boosted): change the boosted creature and boss at the server save |
| `src/utils/tools.hpp` | +4/-0 | fix(boosted): change the boosted creature and boss at the server save |
| `tests/lua/test_base_event_callbacks.lua` | +3/-0 | test: the script tests know the bot features; the two new wands have no mana value |
| `tests/lua/test_command_scripts.lua` | +37/-0 | test: the script tests know the bot features; the two new wands have no mana value |
| `tests/lua/test_daily_reward_windows.lua` | +43/-4 | feat(daily-reward): event multiplier, and a joker for every month missed offline |
| `tests/lua/test_dream_courts_teleport_access.lua` | +35/-20 | test: the script tests know the bot features; the two new wands have no mana value |
| `tests/lua/test_guild_war_kills.lua` | +6/-0 | test: the script tests know the bot features; the two new wands have no mana value |
| `tests/lua/test_guild_war_status.lua` | +3/-2 | test: the script tests know the bot features; the two new wands have no mana value |
| `tests/lua/test_taskboard_module.lua` | +12/-22 | fix(tasks): weekly deliveries ask for the items and amounts of the official game |
| `tests/unit/game/CMakeLists.txt` | +2/-0 | test: unit tests of the bot engine, the log, the console, the garbage collector and the step latency; feat(events): event schedule without years, event status for scripts, client calendar |
| `tests/unit/game/events_scheduler_test.cpp` | +83/-0 | feat(events): event schedule without years, event status for scripts, client calendar |
| `tests/unit/kv/kv_test.cpp` | +13/-0 | feat(kv): save one key at once (kv.persist) |
| `tests/unit/lib/CMakeLists.txt` | +2/-0 | test: unit tests of the bot engine, the log, the console, the garbage collector and the step latency |
| `tests/unit/lua/CMakeLists.txt` | +1/-0 | test: unit tests of the bot engine, the log, the console, the garbage collector and the step latency |
| `tests/unit/players/ping_timeout_test.cpp` | +8/-1 | test(players): players without a client stay in the tests |
| `tests/unit/players/player_events_test.cpp` | +8/-1 | test(players): players without a client stay in the tests |
| `tests/unit/server/CMakeLists.txt` | +2/-1 | test: unit tests of the bot engine, the log, the console, the garbage collector and the step latency |
| `vcproj/canary.vcxproj` | +1/-0 | feat(events): event schedule without years, event status for scripts, client calendar |

## Changed or kept in the 2027-01-02 sync

Lines vs `46493d460`.

| File | +/- | What we changed |
|---|---|---|
| `.github/labeler.yml` | +2/-2 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `.github/scripts/docker-quickstart-smoke.sh` | +0/-39 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `.github/scripts/release_metadata.py` | +3/-6 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `.github/scripts/smoke_test_canary.py` | +0/-15 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `.github/workflows/ci.yml` | +6/-30 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `.github/workflows/mysql-schema-check.yml` | +6/-7 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `.github/workflows/recompile.yml` | +2/-3 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `.github/workflows/repository-audit.yml` | +4/-6 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `.github/workflows/reusable-build-docker.yml` | +4/-55 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `.github/workflows/reusable-build-linux.yml` | +61/-101 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `.github/workflows/reusable-checks.yml` | +3/-8 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `AGENTS.md` | +0/-4 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `CONTRIBUTING.md` | +0/-6 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `docs/README.md` | +0/-2 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `docs/release.md` | +11/-13 | Kept at our version in the 2027-01-02 sync: upstream's change belongs to the world map as text, which the fork leaves out (our map is the 15.40 download). On conflict: keep ours unless the change is about something else. |
| `src/lua/creature/movement.cpp` | +28/-0 | `hasActionId`, `getStepItemIds`, `getEventPositions`: look-ups of the bots' path finding, marked `FORK(bot)`. Keep them next to `hasPosition`. |
| `src/lua/creature/movement.hpp` | +7/-0 | Declares the three look-ups of movement.cpp, marked `FORK(bot)`. |
| `tests/unit/lua/weapon_scripts_test.cpp` | +3/-3 | A worn item that only loses a charge is not taken off (`Game::transformItem`), so the test expects that its script does not run. |
