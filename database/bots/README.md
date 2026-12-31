# Bot data — `database/bots/`

This folder seeds a fresh Canary database with the bot system's runtime data: the
admin account, the bot account and its 997 bot players, the market price
reference, and bot house ownership + furniture.

> **The engine does not read hunt or route data from MySQL.** Since the BOT_CSV
> migration it loads that from `data/bot/authored/*.csv`, which ships in this
> repo — hunt scripts and their waypoints, city routes, POIs, equipment, town
> mapping and travel positions. There is nothing to import for any of it.
> To add or change a hunt script, edit the CSVs — see BOT_SYSTEM_DOCS.md §6c and
> `tools/cfg_importer/`, which imports an OTClient cavebot `.cfg` directly.

## Prerequisites

1. A MySQL/MariaDB database created and reachable.
2. The repo-root **`schema.sql`** already imported into it. (This distribution's
   `schema.sql` intentionally does **not** seed the default god account or sample
   characters — those come from `crystal_bots.sql`.)

## Import

With a shell:

```bash
DB_HOST=127.0.0.1 DB_USER=root DB_PASS=yourpass DB_NAME=crystal ./import.sh
```

Defaults if you omit the variables: host `127.0.0.1`, port `3306`, user `root`,
empty password, database `canary`. Import into a **fresh** database (the data
files use plain `INSERT`s and will conflict on a re-import).

After import, the default admin login is account **`@god`** / password
**`god12345`** — change it after first login.

## Manual import (e.g. MySQL Workbench, no shell)

Run the files in this exact order (foreign-key / dependency order):

| # | File | Contents |
|---|------|----------|
| 00 | `00_bot_schema.sql` | all bot table DDL (`CREATE TABLE IF NOT EXISTS`), including the runtime/telemetry tables `bot_active_players`, `bot_commands`, `bot_chat_emissions`, `bot_hub_presence_60s` |
| 01 | `01_accounts.sql` | god account (`@god` / `god12345`) + bot account |
| 02 | `02_players.sql` | the GOD character + 997 bot players |
| 03 | `03_player_storage.sql` | bot/GOD storage (mount & outfit unlocks, etc.) |
| 11 | `11_bot_market_item_prices.sql` | market price reference (see header) |
| 14 | `14_houses.sql` | house ownership + metadata (bots own 794 of 993 houses) |
| 15 | `15_tile_store.sql` | house furniture/items (per-house serialized tile blobs) |
| 16 | `16_runtime_compatibility.sql` | runtime tables the engine/Lua write (`bot_state_persistence`, `bot_startup_config`, `bot_nav_events`, `bot_test_commands`) + widens `players.onlinetime` and the `player_charms` counters on databases created from an older `schema.sql`. Safe to re-run. |
| 23 | `23_bot_onlinetime_reset.sql` | zeroes the bot account's garbage `onlinetime`. Run with canary stopped. |
| 24 | `24_bot_state_persistence_saved_at.sql` | adds `bot_state_persistence.saved_at`; the engine restores only tasks saved within 24 h. Idempotent. **Must run before** an engine built with it starts. |
| 25 | `25_bot_hunt_danger.sql` | creates `bot_hunt_danger` (learned hunt-danger zones; also in `00_bot_schema.sql`). Idempotent; safe with canary up. Without it zones are memory-only. |
| 26 | `26_monk_conversion.sql` | turns 199 bots (20 % of every loaded/vocation/level-band stratum) into monks / exalted monks IN PLACE — vocation, HP/mana/cap from the 10/10/25 formula, the Monk outfit for half of them. Names, levels and storage unchanged. It is how `02_players.sql` gets its monks (02 is patched by this file, never re-dumped). On a live server run it with canary **stopped** via `tools/bot_population_generator/apply_monk_conversion.sh apply` (backup + exact rollback); `26_monk_conversion.before.sql` is the snapshot rollback, `26_monk_conversion.ids.txt` the converted ids. Idempotent. |
| 27 | `27_bot_state_persistence_adv_trip.sql` | adds `bot_state_persistence.adv_trip`: an Adventurer's Stone trip survives a graceful restart. Idempotent, safe with canary up. Optional: without it the engine leaves the column out (`[ADVSTONE] persist column=0`). |
| 28 | `28_bot_level_redistribution_1800.sql` | max bot level 1200 -> **1800**, 900-1699 from 148 to 310 bots. In-place `UPDATE` by id (`generate.py --emit-update`) of level, vocation (promotion only; the base, monks included, is kept), health(max), mana(max), experience and cap. Names, looks, towns, skills (flat 100) and storage unchanged. On a live server run it with canary **stopped** via `tools/bot_population_generator/apply_level_redistribution.sh apply` (backup + rollback regenerated from the live rows; `dryrun` proves apply/idempotence/rollback on a scratch copy first). `28_bot_level_redistribution_1800.before.sql` is the 2026-12-08 snapshot rollback of the same columns. Idempotent. Ships with the `equipment.csv` 900/1300 rows and the `equipBot` clamp 1200 -> 2000 (bot_engine .so). |
| 29 | `29_bot_hirelings.sql` | the 34 house hirelings of the bot-owned houses (30 owners) with neutral seller names, plus every hireling skill/outfit unlocked for every bot (KV). Spawned at startup by the hireling system. Re-runnable. |
| 30 | `30_first_start.sql` | marks the game migrations and quest key renames of today as done. Without it the first start of a fresh database takes minutes and 512 bots lose their wagon ticket. A server that was started before has the marks already. Idempotent. |
| 31 | `31_bot_account_password.sql` | the bot account (65000) had a public password; now no password matches it. A password you chose is kept. Idempotent. |

The numbering has gaps because the files that filled them seeded the old
hunt/route/equipment tables. Those are CSV now, and the tables are gone.

Then bump the auto-increment so new registrations don't collide with the seeded
bot id range:

```sql
ALTER TABLE `accounts` AUTO_INCREMENT = 65001;
ALTER TABLE `players`  AUTO_INCREMENT = 66100;
```

Defaults of `import.sh` if you omit the variables: host `127.0.0.1`, port `3306`, user `root`,
empty password, database `crystal`, world 1. Import into a **fresh** database: the data uses
plain `INSERT`s and conflicts on a re-import. The file ends with the id-range bump
(`accounts` AUTO_INCREMENT 65001, `players` 66100) that keeps new registrations clear of the
bot ids. It takes about half a minute on a local MariaDB.

**Multi-world (Crystal).** The data loads into world 1 (`players.world_id`, `houses`,
`house_lists`, `tile_store` default to 1). For another world, create its `worlds` row first and
run `WORLD_ID=<id> ./import.sh`: the bot players, houses, house lists, tile_store and
`bot_house_origin*` rows are re-tagged afterwards. Player names and ids are global in Crystal's
schema, so a SECOND world on the same database needs its own population
(`tools/bot_population_generator/generate.py --world-id <id>` with a different id range and
names), not a second copy of this data. The world-scoped bot tables (`bot_hunt_danger`,
`bot_hunt_script_stats`, `bot_startup_config`, `bot_commands`, `bot_test_commands`,
`bot_house_origin*`) carry `world_id`; a queued `bot_commands` row runs on the server of its
`world_id` (default 1).

After import, the default admin login is account **`@god`** / password **`god12345`** —
change the password after the first login.

## What is in `crystal_bots.sql`

The file is built from the numbered SQL parts the project is developed with, in their
fresh-install order; each part starts with a `-- part NN_name.sql` banner, and a comment
that names a numbered file means that part.

| part | contents |
|---|---|
| `00_bot_schema` | all bot table DDL (`CREATE TABLE IF NOT EXISTS`), including the runtime/telemetry tables `bot_active_players`, `bot_pool_retired`, `bot_commands`, `bot_chat_emissions`, `bot_hub_presence_60s` |
| `01_accounts` | god account (`@god` / `god12345`) + bot account |
| `02_players` | the GOD character + the 997 bot players |
| `03_player_storage` | bot/GOD storage (mount & outfit unlocks, etc.) |
| `04`–`10` | hunt scripts, waypoints, targets, fields, exclusion zones, city routes and their waypoints |
| `11_bot_market_item_prices` | market price reference (attribution in its header) |
| `12_bot_equipment`, `13_bot_town_mapping` | per level/vocation equipment loadouts; source-town → town mapping |
| `14_houses`, `15_tile_store` | house ownership + metadata, and the furniture in those houses |
| `16_ice_fishing_waypoints` | tags the 25 Ice Fishing Svargrond stands with the `fish:0,1` marker |
| `16_runtime_compatibility` | runtime tables the engine/Lua write (`bot_state_persistence`, `bot_startup_config`, `bot_nav_events`, `bot_test_commands`) + wider `players.onlinetime` and `player_charms` counters |
| `21_hunt_script_stats` | `bot_hunt_script_stats` (per-world successful hunts / kills counted at the end of a hunt) |
| `23`–`25`, `27` | bot `onlinetime` reset; `bot_state_persistence.saved_at`; `bot_hunt_danger` (learned hunt-danger zones); `bot_state_persistence.adv_trip` |
| `26_monk_conversion`, `28_bot_level_redistribution_1800` | 199 bots turned into monks / exalted monks; the level spread up to 1800 |
| `29_crystal_outfits_mounts` | converts Canary's outfit / mount storage ranges into Crystal's `player_outfits`, `player_mounts` and `players.currentmount`. It must run before the first server start: Crystal's first boot drops those storage rows |
| `30_bot_account_premium` | moves the bot account's premium end to now + `premdays` (else the bots are not premium and premium spells fail) |
| `31_bot_hirelings` | the 34 house hirelings of the bot-owned houses + every hireling skill/outfit unlocked for every bot (KV) |
| `32_canary_prod_state` | **the bots continue from the final state of the Canary server they ran on**: updates the 997 bot players in place (level, experience, skills, balance, position, town, looks, ...) and replaces their items, depot inbox, storage, KV, prey/taskhunt/charms/bosstiary/wheel/rewards/hirelings, the 993 houses (owner/paid/bids/state) + their furniture, bot market offers, hunt danger/stats, market prices, and the bot-claimed house record (`bot_house_origin*`). Then `29` and `31` run again (the production storage carries the Canary outfit/mount ranges; the KV replacement drops the hireling unlocks) |
| `33_first_start` | marks the game migrations and quest key renames of today as done: a new server has no old data, and running them over every character took a minute and a half or more at the first start and cost 512 characters their wagon ticket. Later migrations still run |
| id-range bump | `ALTER TABLE accounts AUTO_INCREMENT = 65001; ALTER TABLE players AUTO_INCREMENT = 66100;` |

Not in it: guilds (rebuilt from `data/bot/authored/bot_guilds.csv` at boot), `bot_startup_config`
rows and telemetry.

## Upgrading an existing install

Never import `crystal_bots.sql` over an existing install: it is meant for an empty database and
stops at the first duplicate key. Each release ships an SQL zip with `UPGRADE.md` and `upgrade.sh`: the files
added to `import.sh`'s `FILES` list since the release you run, then any new upgrade-only file
(`9N_*.sql` in this folder: never part of a fresh install, it brings an existing database to what
a fresh install creates), all safe on an existing database. Lua migrations (`data/migrations/`)
run by themselves at the next server start.

| upgrade-only file | since | what it does |
|---|---|---|
| `92_bot_pool_expert_pvp.sql` | v2026.12.18 | `bot_pool_retired` (the server also creates it at startup), `player_kills.weight` (Expert PvP, = migration 71) and `db_version` 71 |
| `93_first_start.sql` | v2026.12.18 | the same marks as part `33_first_start`. A server that was started before has them already, then it changes nothing |
| `94_bounty_task_columns.sql` | v2026.12.18 | `player_bounty_tasks`: reroll tokens and talisman levels up to 255 (= migration 72) and `db_version` 72 |
| `95_bot_account_password.sql` | v2026.12.18 | the account that owns the bots had a public password; now no password matches it. A password you chose is kept |

## Schema and `db_version`

- The bot schema is **not** a numbered migration. `data-otservbr-global/migrations/` holds
  upstream's files only, so `db_version` tracks upstream and upstream's own migrations always
  apply. `tools/fork_delta_check.sh` fails if a fork-owned file appears there (#150).
- `91_upstream_1525_schema.sql` is a **cutover-only** script, not part of the import above. It
  reconciles a database last used by the 15.00 bot server (which our old `62.lua` left at
  `db_version=62`) with upstream's migrations 56-59 and sets `db_version=59`. Run it once, with
  canary stopped and after a mysqldump, before the 15.25 port binary first starts. It is
  idempotent.

## Notes

- **No personal data.** The god account ships with the documented default
  login (account `@god` / password `god12345`), emails are placeholders, and
  last-login IPs are zeroed. Change the password after first login.
- **Data provenance** (`source` / `source_file`) is generic in the distributed
  authored CSVs; the functional `source_name` routing key on city routes is kept.
  Wiki-derived market prices are attributed under CC BY-SA 3.0 — see the header
  of `11_bot_market_item_prices.sql` and `THIRD_PARTY_NOTICES.md`.
- **House data** (`14_houses.sql` / `15_tile_store.sql`) pre-seeds bot house
  ownership and the furniture in those houses. House ids match the bundled
  `otservbr` map, so import these into the same map distribution. All owned
  houses belong to bots (account `65000`); there is no real-player ownership or
  bid data. Houses left unowned (owner `0`) simply won't render their stored
  items until a bot claims them.
- **Bot count at runtime** is controlled by `botPlayersOnline` in `config.lua`
  (default 500, capped at the 997 seeded). You do not need all of them online.
- To regenerate the bot population at a different size/name-set, see
  `tools/bot_population_generator/` (a maintainer tool: it writes the numbered parts of the
  development repository, which are merged into `crystal_bots.sql` for a release).
