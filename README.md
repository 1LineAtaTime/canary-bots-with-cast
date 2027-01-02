# Canary Bots with Cast

A ready-to-run fork of the [OpenTibiaBR / Canary](https://github.com/opentibiabr/canary)
MMORPG server that adds **autonomous bot players** and a **cast (spectator)
system** — so a fresh server feels populated, and anyone can watch a live
character (including bots) without an account.

- **Bot players** hunt, travel between cities, chat, trade on the market, own
  houses, form parties and guilds, take part in seasonal events and boss raids, and
  defend themselves. You choose how many are online, and how big the bot pool is (997 by default).
- **Cast** lets spectators log in with the account name `@cast` and watch any bot;
  bots broadcast automatically and wake on click. Players stream with upstream
  Canary's built-in livestream (`!livestream on`), watched through `@livestream`.
- Speaks **protocol 15.32** (upstream Canary 3.7.1) with the **Tibia 15.40 world map** on the `beta` branch.

## What's in it

**World & liveness**
- Bots idle, wander, dwell at points of interest, and travel between 14 cities on their own.
- **Ambient roam** — bots materialise on a vetted tile just off your screen, wander nearby across floors, then hibernate back when you leave, so the world feels lived-in wherever *you* are. Ambient bots stay inside city areas by default (`botAmbientCitiesOnly`).
- Bots nobody can see **hibernate**; they wake within 100-200 ms when a player or cast viewer arrives, and never appear on a real player's screen out of thin air.
- **Proximity weighting** biases what hibernated bots do next toward where real players are.
- **Rookstayers**: a few low-level bots live in the towns of Rookgaard, Dawnport and Newhaven, on top of your bot count
  (`botRookstayersPct` in `config.lua`, 0 = none). They start no fights and only defend themselves.
- **Density caps** keep a crowd from piling onto one player, in three concentric rings.
- Human motion: mid-walk pauses, turn-in-place fidgets, mounts, per-bot outfits and personalities.
- Bots occasionally **drop a cheap item** where they stop, leaving litter that makes areas look used.

**Seasonal events**
- The events run on Canary's **event scheduler** and come back every year without edits: fixed days, a day of the month, or the
  n-th weekday of a month. The bonus weekends (XP/Skill, Double Skill, Rapid Respawn, Double Daily Reward) follow Global's pattern.
- At startup the server writes `data/XML/events_calendar.xml` (this year's and next year's windows) for the website and the client's calendar.
- Bots join the events the way players do: **A Piece of Cake**, **Halloween**, **Full Moon** and **Cooking**, **Mini World Changes**,
  **The Lightbearer**, **Christmas**, **Winterlight Solstice**, **Orcsoberfest**, **Rise of Devovorga**, **Nimmersatt's Lair**,
  **Last Creep Standing**, **A Pirate's Death to Me** and more. Each event stage has its own strategy.
- One GM command for every event: **`/event list`**, `/event info <id>`, `/event start <id> [days]`, `/event stop <id>`,
  `/event clear <id>` (back to the schedule) and `/event date <yyyy-mm-dd>`.
- Bots that join are capped per event, roll a join chance (`botEventJoinChancePct`), and leave on their own.

**Server-save rhythm**
- The **daily reward** can be claimed once per server-save period, as on Global (missed periods
  use a Reward Joker, else the streak resets); one **Reward Joker** arrives at the first server save
  of each month (at most 3).
- The **Dream Scar** champion follows the fixed five-boss cycle and moves on once per server save.
- Rashid, the Dream Courts, raid weekdays, the Heart of Destruction vortex, the boosted creature
  and boss, and house auctions all follow the server save.
- **Oramond voting**: Rathleton's magistrate topics (shortcut, dungeon, boss, raid) are decided by
  player votes cast at Marvin, counted every 14 days at the Monday server save, as on Global.
- **Simulated bot votes**: bots also vote, without being awake: in Oramond, for a wizard in The Colours of Magic, and
  towards the shared goals of Bewitched, Demon's Lullaby, the Autumn Vintage and the Tibia Anniversary. Every chance
  is a `botVotes*` setting in `config.lua`; `/botvotes status` shows the counts.

**Boss raids**
- Once a day about 38 bots do **warzones 1, 2 and 3** as one group, and later the same day **warzones 4, 5 and 6**. They come
  from different cities through the gnome entrances, clear the way behind the main tank, kill the three bosses and go home.
- Every vocation has its own part in each fight: who holds the boss, who heals, who shoots from the rows behind.
- Time of day, group size, lowest levels and how well they fight (in percent) are in the "BOSS RAIDS" section of `config.lua`.
  Watch one in the cast: the server window names the main tank when a raid is called.

**Navigation**
- True **multi-floor routing** over a portal graph — stairs, ladders, ropes, holes and teleporters.
- **Door-aware planner**: doors are waypoints, and a bot walks to a far blocking door and opens it.
- **City-route detour splicing** removes pointless z-excursions from authored routes.
- Per-bot **path jitter**, **walking lanes**, **junction branching** and **route-phase desync** — two bots on the same street pick different tiles instead of forming a conga line.
- **NPC approach anchors** so a bot walks up to an NPC and greets it, instead of standing on top of it.
- Tick deadlines and caches keep pathfinding off the critical path; an offline simulator gates changes.

**Hunting**
- 353 enabled hunt scripts, including multi-leg quest routes, with one bot per spawn.
- **Lure mode** — hold fire, walk the patrol while a pack trails you, then engage it all at once.
- **Kite-backtrack** — a cornered keep-distance bot retraces walked waypoints instead of tanking.
- Bots **loot the corpses** they killed (in a team of bots, whoever is closest), and buy potions, food and runes.
- Supply behaviour: potions, food, **rune crafting**, and **fishing** (they fight back at the shore).

**Parties & guilds**
- Bots accept your party invite from the client, and **walk in to assemble** rather than teleporting.
- Followers trail the leader's actual path, replaying floor transitions exactly.
- Bot-led party hunts with elected leadership, a bounded wait for stragglers, and a population cap.
- **Bot guilds and alliances**; an attacked guild bot calls its allies. Player guilds can invite bots
  (`/botguild invite <bot>`), and those bots may come to help when a player attacks a member.

**Combat & PvP**
- Vocation-appropriate spell ladders (monks included), healing, support spells and runes.
- Self-defense, retaliation, and a party that joins its leader's fight.
- Occasional **gang raids** and random PK, all observer-gated and rate-limited.
- **Expert PvP** (`worldType = "expert-pvp"`): the PvP modes of the client, with skulls and frags to match.
- **How well bots fight**, in percent: one number each for hunting alone, teams of bots, teams with a real player, PvP, events and
  warzones ("BOT EFFICIENCY" section of `config.lua`). 100 is the default; at 80 every bot lets one turn in five pass.

**Market — an Auction-House bot, like AHbot on WoW emulators**
- Ships with a **pre-populated market**, so the board is never empty on a fresh server.
- **Survives long breaks**: bot offers that got old while the server was off get new dates at the next start, and a
  thin or empty board fills itself in the background while you play.
- Bots **continuously create new buy and sell orders**, cancel stale ones, and re-stock the book.
- **Real player orders are prioritised**: every offer owned by a human gets its own independent roll each sweep, then a price gate — bots deliberately overpay on the sell side and under-bid on the buy side so a fairly-priced listing actually clears.
- Depth caps steer new offers to empty books; no-reference items are guarded against gold-faucet abuse.
- Every knob is in `config.lua`, and each sweep logs one `[MARKET_ACCEPT]` line with a per-reason breakdown, so "why was my offer not accepted" is answerable from the journal.

**Chat & trade**
- ~4,400-template corpus: observer-gated local banter, keyword replies, and PMs (even to hibernated bots).
- Trade adverts on the **Advertising** channel, deduplicated across the whole population.
- Trade with a bot through the normal trade window; `wts`/`wtb` lines on Advertising get a PM quote,
  and a bot that agrees walks over to you to trade. World Chat "lf ek, ed 300+" recruits bots into your team.

**Houses & shrines**
- Bots own and furnish ~794 houses; they idle, use hirelings, train on dummies and use lockers.
- Players can claim or sub-own a bot house; releasing it hands it back with the furniture restored.
- Bots idle at **reward and imbuing shrines**, including shrines standing inside houses.

**Population**
- **Bot pool from `config.lua`**: `botPoolSize`, `botMinLevel` and `botMaxLevel` (997, 8 and 1300;
  the shipped database goes up to 1800 and is scaled down at the first start). At startup the server reconciles the bot characters with them: a smaller
  pool retires bots (kept in the database with their items and houses, never loaded), a bigger
  one brings retired bots back first and then creates new ones (unique names, vocations and towns
  kept balanced), and a new level range re-levels the pool. Unchanged values write nothing.
- **Time-of-day population** (off by default, `botPopulationTimeOfDay`): the online bots follow
  24 hourly percentages of `botPlayersOnline`, with a hard floor and a per-minute login/logout
  limit. Only bots between tasks log out, and never one a player can see.

**Engine & operations**
- The bot engine is a **modular C++ shared library** — ~136k lines across **48 source files** compiled into one `libbot_engine.so` (linked statically into `canary.exe` on Windows).
- **Server console**: type GM commands into the server window (`help` lists them); `log bots debug` shows what the bots do.
- **Hot-reload** (Linux): `/cavebot reload` swaps the engine and re-reads all authored data with no server restart.
- Authored bot data is **CSV in git** (`data/bot/authored/`) — no database round-trip to add a hunt.
- Deep `/cavebot` command surface, debug mode with a live ASCII heartbeat grid, and a perf-gate harness.
- A **live World Map** web page showing where every online character is (see below).

---

Behavior, commands, and tuning: **[data/scripts/lib/BOT_SYSTEM_DOCS.md](data/scripts/lib/BOT_SYSTEM_DOCS.md)**.
Complete developer documentation (architecture, behavior internals, performance,
and tuning) for continuing development: **[data/scripts/lib/BOT_SYSTEM_DOCS_EXTENDED.md](data/scripts/lib/BOT_SYSTEM_DOCS_EXTENDED.md)**.

## 🎥 Demo

Clips of the bot system in action — 720p/60fps (the two ~5-minute "tour" clips are 480p/60fps). Click any clip to play.

Only the "GOD" and "Legolas" characters are being controlled manually to demonstrate the bot features. The rest of the players are ALL bots.

### Bots living in the world

**Bots walking around the city**

https://github.com/user-attachments/assets/dbed64ea-f161-43d2-9145-d106bedecf01

**Adventurer-stone bots**

https://github.com/user-attachments/assets/762f2661-866e-43f5-8c08-980f7c166a36

**Houses owned &amp; decorated by bots**

https://github.com/user-attachments/assets/282b8c4e-047e-4dd3-bb2d-3972e45b9d56

### Hunting &amp; questing

**Bot team hunt** _(~5 min, in 3 parts)_

Part 1

https://github.com/user-attachments/assets/71c8b5b1-83c7-4b7c-b3db-4c9e2c5f3385

Part 2

https://github.com/user-attachments/assets/aad08b1e-14e1-4835-b701-d13a2c23b992

Part 3

https://github.com/user-attachments/assets/318778e7-ac0a-4ef7-a292-df20398615e5

**Bots questing**

https://github.com/user-attachments/assets/677683d3-a918-4173-9fa2-84a8b06a31fa

**Full tour — depot, cities &amp; more** _(~5 min)_

https://github.com/user-attachments/assets/5c86888e-603b-4c44-9041-f940f94e14ad

### PvP / PK

**PK bot team jumping a player**

https://github.com/user-attachments/assets/6ed612d8-e7cc-43e0-8032-c52b8664483e

**PK bot chasing a player**

https://github.com/user-attachments/assets/21e2b835-3b74-4758-9b87-460d076bb60b

### Systems

**Cast character list**

https://github.com/user-attachments/assets/f8275ba5-20b4-4e05-82fe-6592361d3c8f

**Market bot offers**

https://github.com/user-attachments/assets/022c82b5-0315-4f14-a618-3c7d3e77eca1

## 📸 Screenshots

### Live World Map

A MyAAC Community page plotting every online bot from the position columns
the server already persists — no extra telemetry, no load on the game server.

**Overview** — floor-agnostic, every character by x/y over the world artwork:

![World Map — Overview](assets/pics/world-map-overview.png)

**Floors** — per-floor minimap renders with a `− 7 +` stepper, showing only the
characters actually on that floor:

![World Map — Floors](assets/pics/world-map-floors.png)

### Market

Bots keep the auction house stocked and clear real players' orders:

![Bot market offers](assets/pics/market.png)

### Advertising channel

Bots post deduplicated trade adverts, so the trade channel is never dead:

![Bots on the Advertising channel](assets/pics/advertising-channel.png)

### Cast chat — live bot activity log

While spectating, the Cast Chat channel streams what the bot is actually doing,
which doubles as the debugging surface:

![Cast chat with bot activity log](assets/pics/cast-chat-bot-log.png)

> [!NOTE]
> **Base version.** The latest release is forked from `opentibiabr/canary` at commit
> **`ded10949d`** (2026-02-19, protocol 15.00). The `beta` branch merges upstream up to
> **`46493d460`** (2027-01-01, Canary 3.7.1, **protocol 15.32**), with upstream's commits
> kept as they are, and adds the bot + cast features on top.

## Tested on

| | |
|---|---|
| Host | Proxmox LXC container |
| OS | Ubuntu 22.04.5 LTS (kernel 6.8.x) |
| CPU | Intel Core i5-6260U (4 vCPU) |
| RAM | 8 GB |
| DB | MySQL / MariaDB |
| Web | nginx + php-fpm 8.1 + MyAAC |
| Client | Protocol 15.32, checked with the official 15.32 client: login, bot camera (a hunt and two raids), chat, party, trade, market, highscores and the Expert PvP modes |

It runs comfortably with a few hundred bots online on this modest spec.

**ARM64 VPS:** the AMD64 release also runs under QEMU user emulation (`qemu-user-static`,
`platform: linux/amd64`; tested on a 2-vCPU Ubuntu 24.04 VPS, not a native ARM64 build).
Bot startup paces itself to the server's load, so expect a slower startup there; watch the
`[BOT_BATCH]` progress lines. Details: `data/scripts/lib/BOT_SYSTEM_DOCS.md` §2.

---

## Quick start

There are two ways to run it: **use our prebuilt packages** (no compiler needed), or
**build the server yourself**. Either way you also need a MySQL/MariaDB database and the
world map, which is not shipped here.

> [!IMPORTANT]
> **`beta` speaks protocol 15.32; the latest release speaks 15.00.**
> - Client for beta: the **official 15.32 client** ([download](https://github.com/dudantas/tibia-client/releases/tag/15.32.fc9100)). **OTClient cannot speak 15.32 yet:** version 4.2
>   knows protocols up to 15.25 and misreads the creatures of 15.32. If you want to play with OTClient, use the latest release.
>   Upstream also accepts 11.00 and 8.60 clients (`allowOldProtocol`, [multiprotocol.md](docs/systems/multiprotocol.md)); we have not tested those with bots or cast.
> - World map: the **Tibia 15.40** map, [`otservbr.otbm`](https://github.com/1LineAtaTime/canary-bots-with-cast/releases/download/map-15.40/otservbr.otbm). The server downloads it by itself when the file is
>   missing (the latest release uses upstream's v3.4.0). The new islands of 15.40 are in it, but a 15.32 client does not know
>   some of their items, so they look unfinished there and nothing lives on them yet. The rest of the world is complete.

### Which download?

| Channel | Where | What it is |
|---|---|---|
| **Latest release** (stable) | [Releases → Latest](https://github.com/1LineAtaTime/canary-bots-with-cast/releases/latest) | A versioned, tested package. Use this unless you want the newest changes. |
| **Beta pre-release** (automatic) | [`ci-beta`](https://github.com/1LineAtaTime/canary-bots-with-cast/releases/tag/ci-beta) | Built automatically from the [`beta`](https://github.com/1LineAtaTime/canary-bots-with-cast/tree/beta) branch, at most once a day and only when `beta` has new commits. Newest fixes and features, **not** manually tested. Always a pre-release, never "Latest". |

Each release's notes list its exact assets and step-by-step commands; the summary below
applies to both.

---

### Option A — Use our release packages

Pick **one** of the two paths: a fresh install, or upgrading an install you already run.

#### A1. Fresh install

1. Download the binaries for your OS plus the runtime data:
   - **Linux x64:** `canary` + `libbot_engine.so` (beta: `canary-bots-beta-linux-x64.tar.gz`).
     Needs glibc ≥ 2.35 and GCC 13's `libstdc++` (Ubuntu 24.04 has it; on Ubuntu 22.04
     install `libstdc++6` from `ppa:ubuntu-toolchain-r/test`).
   - **Windows x64:** `canary.exe` (beta: `canary-bots-beta-win64.zip`). The bot engine is
     linked in: no DLLs, no VC++ redistributable.
   - **Runtime data** (`data/`, `data-otservbr-global/`, `database/`, `schema.sql`,
     `config.lua.dist`; beta: `canary-bots-beta-runtime.tar.gz`). Extract it next to the binaries.
2. Download the world map into `data-otservbr-global/world/`: [`otservbr.otbm`](https://github.com/1LineAtaTime/canary-bots-with-cast/releases/download/map-15.40/otservbr.otbm) for beta,
   upstream's [v3.4.0](https://github.com/opentibiabr/canary/releases/download/v3.4.0/otservbr.otbm) for the latest release.
   (With no map file the server downloads `mapDownloadUrl` itself.)
3. Create the database:
   ```bash
   mysql -u root -p -e "CREATE DATABASE canary DEFAULT CHARACTER SET utf8mb3;"
   ```
   - **Beta:** import the ready-made database from `canary-bots-beta-db-fresh.zip`:
     `mysql -u root -p canary < canary-bots-beta-fresh.sql`
   - **Versioned release:** import `schema.sql`, then the bot data:
     `cd database/bots && DB_USER=root DB_PASS=yourpass DB_NAME=canary ./import.sh`
4. `cp config.lua.dist config.lua`, then set your `mysql*` connection and `ip`.
5. Start `canary` (`canary.exe` on Windows). The first boot finishes the Lua migrations.

Default admin login: account **`@god`** / password **`god12345`**. Change it after the first login.

#### A2. Upgrading an existing install

1. Stop the server and back up the database (`mysqldump`).
2. Apply the new SQL, in order:
   - **Beta:** extract `canary-bots-beta-sql.zip` and run `upgrade.sh` (or the files in
     `upgrade/`, in the order `UPGRADE.md` lists). It upgrades a database from the previous
     versioned release; the CI checks that the result is identical to a fresh install.
   - **Versioned release:** run the `database/bots/*.sql` files that are new since your
     version (see [database/bots/README.md](database/bots/README.md)).
3. Replace the binaries, `data/` and `data-otservbr-global/`. Keep your `config.lua`
   (compare it with the new `config.lua.dist` for new keys).
4. Start the server: it applies any new Lua migration by itself.

**From the 15.00 release (`v2026.09.01`) to the 15.32 beta**, also:
- The beta `upgrade.sh` re-runs `00_bot_schema.sql` and ends with
  `91_upstream_1525_schema.sql`: upstream's migrations 56-59 (account indexes,
  `players.comment`, livestream casters, `players.expert_pvp_mode`), then `db_version = 59`.
  Run it with the server **stopped**; a newer server on an un-upgraded database fails every
  player save. The server then runs upstream's migrations 60-62 by itself at the next start.
- Delete the old `data-otservbr-global/world/otservbr.otbm`: the server only downloads a map when the file is missing.
- New `config.lua` keys come from upstream (`dispatcher*`, `monsterCompute*`, `livestream*`, …)
  and from this fork; every key has a default.
- Update the client to 15.32, and copy the new `deployment/web/login.php` over your website's copy.
- There is no way back to 15.00 on the same database: restore your backup to downgrade.

**From an earlier 15.25 beta** the same steps apply. The files are safe to run again, and nothing is converted twice.

> Never import the fresh-install database over an existing install: it replaces your
> accounts and characters.

---

### Option B — Build the server yourself

The build toolchain (vcpkg + CMake) is identical to upstream Canary. If you are new to
building Canary, follow the official
[build guides](https://github.com/opentibiabr/canary/tree/main/docs/building) for the
vcpkg/`VCPKG_ROOT` setup first, then build **this** repo (it already contains the bot
engine source). Use `main` for the latest release, or `beta` for the newest changes.

#### B1. Linux

```bash
git clone https://github.com/1LineAtaTime/canary-bots-with-cast.git canary-bots
cd canary-bots            # git checkout beta   for the newest changes
cmake --preset linux-release -DTOGGLE_BIN_FOLDER=ON
cmake --build --preset linux-release -j4
# Low-RAM machines: build with fewer jobs, e.g.
#   cmake --build build/linux-release -j2
```

Outputs `canary` and `libbot_engine.so` under `build/linux-release/bin/`. Copy both into
your server working directory. The release preset uses `-march=native`; to build binaries
for other machines on the `beta` branch, add `-DCANARY_TARGET_ARCH=x86-64-v2`.

#### B2. Windows (`beta` branch; part of the next release)

```powershell
cmake --preset windows-release
cmake --build --preset windows-release
```

Builds one `canary.exe` with the bot engine linked in statically. The preset targets the
VS 2026 toolset (`v145`); with VS 2022, override `VCPKG_PLATFORM_TOOLSET` to `v143` in a
local `CMakeUserPresets.json` (gitignored) instead of editing the preset. There is no
`/cavebot reload` on Windows: restart the server instead.

#### B3. Database

- **Fresh install:**
  ```bash
  mysql -u root -p -e "CREATE DATABASE canary DEFAULT CHARACTER SET utf8mb3;"
  mysql -u root -p canary < schema.sql
  # Seed the bot data (god account, bot account, bots, market, houses, …):
  cd database/bots && DB_USER=root DB_PASS=yourpass DB_NAME=canary ./import.sh
  ```
  See [database/bots/README.md](database/bots/README.md) for the manual import order.
- **Upgrading an existing database:** stop the server, back up, then run the
  `database/bots/*.sql` files added since the version you built before, in numeric order
  (the table in [database/bots/README.md](database/bots/README.md) says which ones are
  safe to re-run). The server applies its own Lua migrations at the next start.
  Coming from 15.00 (`v2026.09.01` or older): re-run `00_bot_schema.sql`, the new files,
  then `91_upstream_1525_schema.sql` last (see A2).

#### B4. Configure and run

```bash
cp config.lua.dist config.lua
```

Edit `config.lua`: set your `mysql*` connection, `ip = "127.0.0.1"` for a local install,
and the bot keys (see below). The server downloads the world map at the first start (`mapDownloadUrl`),
or place your own `otservbr.otbm` per `mapName`. Then start `canary` (on Linux the `.so` is loaded automatically).
Connect with a client for protocol 15.32 (beta) or 15.00 (latest release), through
the HTTP login below.

---

### Optional: website, cast and client

- **Website / login:** OTClient at protocol 13+ normally logs in over HTTP through
  `login.php` (the game server's port 7171 is the alternative). Install [MyAAC](https://github.com/slawkens/myaac) and drop in our
  `deployment/web/login.php`: it serves the normal account login and routes the viewer
  accounts `@cast` (bot camera) and `@livestream` (players' livestreams). See
  [deployment/client/README.md](deployment/client/README.md) for the OTClient `init.lua`
  (`Services` / `Servers_init`) settings.
- **World Map page:** `deployment/web/plugins/worldmap/` — a MyAAC plugin that
  adds a live map under *Community* showing where every online bot is, with a
  floor-agnostic overview layer and a per-floor layer. It reads the position
  columns the server already persists, so it costs the game server nothing.
  Install notes: [plugins/worldmap/README.md](deployment/web/plugins/worldmap/README.md).
- **Client:** beta needs the official 15.32 client ([download](https://github.com/dudantas/tibia-client/releases/tag/15.32.fc9100)). OTClient works with the latest release (15.00), and with
  beta once it supports 15.32.

---

## Bots at a glance

- **How many:** `botPlayersOnline` in `config.lua` (default `500`, up to `botPoolSize`).
- **What they do:** idle/wander, walk to POIs (depot/temple/shops/NPCs), hunt,
  travel by boat, chat (observer-gated banter + trade ads + keyword replies),
  trade on the market, own & furnish houses, form parties, join events and boss raids, defend themselves,
  and occasionally run gang raids. Bots no one can see **hibernate** to keep CPU
  flat and **wake** when a player or cast viewer comes near.
- **Geared & alive:** level/vocation-appropriate equipment with forge tiers and
  imbuements, mounts, human-like mid-walk pauses, and the occasional dropped item.

### Key commands

**Player-facing** — anyone can use these:

| Command | Purpose |
|---|---|
| `/cavebot claim [name]` | **Reserve the hunt spawn you're standing in** — the bot working it leaves and no bot takes it for ~1h. It also flags you as hunting, so while you're outside a town, wandering bots stay away and the hunt selector stops steering bots toward you. |
| `/cavebot release` | Release the spawn **and** clear the hunting flag |
| `/party <vocs> [min,max] [teleport]` | Summon bots into your party — e.g. `/party ek,ed 100,500`. They **walk in** to assemble; `teleport` forces instant assembly instead |
| `/party leave` | Dismiss your party bots (each rolls its next activity from where it stands) |
| `/botguild invite <bot>` | Guild leader or vice-leader: invite a bot player into your guild. It accepts or declines (max 5 bots per guild, level up to 3x your top member, never while your guild is at war) and PMs you the answer. `!botguild` works too; so does PMing the bot `ginvite` |
| `/botguild kick <bot>` | Guild leader or vice-leader: remove a bot from your guild (or PM it `gkick`) |
| `/botguild list` | The bots in your guild. Bots in your guild may come to help when a player attacks you or them, then go on with their day |
| `/event list` · `/event info <id>` | *(GM)* The event schedule; `start`, `stop` and `clear` change it |
| *(client invite)* | Inviting a bot from the game client works too — it accepts after 1.5-4.5s unless it's mid-fight or on a bot party hunt |
| `!livestream on` · `!livestream off` | Start / stop streaming your character (upstream's livestream; beta) |
| `/cast on` · `/cast off` | This fork's player cast. On beta only when `allowPlayerCast = true` in `config.lua` (default `false`) |
| `/house "<name>" owner` | Claim a free bot house (needs no house + enough gold for rent) |
| `/house "<name>" sub-owner` | Become sub-owner of a bot house |
| `/house "<name>" release` | Release a house you claimed — the bot reclaims it, furniture restored verbatim |

Spectate: log in with account name **`@cast`** (no password) to watch a bot, or
**`@livestream`** to watch a player's livestream (beta), and pick a character.

Full command list: [BOT_SYSTEM_DOCS.md §12](data/scripts/lib/BOT_SYSTEM_DOCS.md).

### Configuration (`config.lua`)

All **392** `bot*` keys live in `config.lua` — there is deliberately no second
config file and no override layer. Changing a **value** is hot
(`/cavebot _global reloadconfig`); adding or renaming a key needs a rebuild.

```lua
botPlayersOnline       = 500    -- how many bots load at startup (0 disables)
botPlayersShowAsOnline = true   -- count bots in the online list
botDensityCapEnabled   = true   -- cap how many bots wake around a player
botRoamEnable          = true   -- ambient roam: bots wander near players
botTelemetryEnabled    = false  -- leave off in production
botGuildsEnable        = true   -- bot guilds + alliances (bot_guilds.csv)
botGuildAssistEnable   = true   -- an attacked guild bot / real guild member calls the guild's bots
botGuildPlayersEnable  = true   -- player guilds may invite bots (/botguild invite <bot>)
```

The three guild features are **on by default**; set a key to `false` to turn one off.

#### What a bot decides to do — the percentage tables

The odds governing **what a bot does next** are three tables. **A and B must each
sum to 100**; if one doesn't, the server boots anyway, uses the numbers as
written, and stamps `TABLE A/B INVALID` on `/cavebot botcfg` until you fix it.

**TABLE A — which activity to start** (sampled every `botActivityRerollCooldownSec`, 30s):

```lua
botActivityDwell  = 12   -- stand around / micro-idle
botActivityPoi    = 30   -- walk to a point of interest  -> TABLE B
botActivityHunt   = 10   -- take a hunt script
botActivityParty  = 2    -- form or join a party hunt
botActivityTravel = 46   -- travel to another city
```

**TABLE B — which POI**, rolled over what the bot's current town actually has:

```lua
botPoiDepot = 19   botPoiDepotOutside = 9   botPoiTemple = 5
botPoiBoat  = 8    botPoiShop         = 5   botPoiNpc    = 13
botPoiWater = 14   botPoiHouse        = 13  botPoiAdvStone = 6
botPoiRewardShrine = 4   botPoiImbuingShrine = 4
```

**TABLE C — what to do inside a house** (`botPoiHouse` only opens the door):

```lua
botHouseIdle = 26   botHouseHireling = 20   botHouseDummy = 20
botHouseLocker = 19 botHouseShrine   = 15
```

`botActivityRerollCooldownSec` is the biggest single lever — it scales every
activity's absolute rate at once. Run **`/cavebot activity`** to see nominal vs
eligible vs *realised* shares, split by awake and hibernated.

Other weight-style keys worth knowing: `botRoam*` (ambient roam), `botMarket*`
(auction-house behaviour), `botGang*` (raid odds), `botWalkPause*` /
`botJitter*` (human motion), `botDensityCap*` (crowding), `botProx*`
(player-proximity weighting), and `botFidgetChancePct` (item drops).

Every key is documented inline in `config.lua.dist` and grouped in
[BOT_SYSTEM_DOCS.md §13](data/scripts/lib/BOT_SYSTEM_DOCS.md).

---

### Adding your own hunt routes

Record a route with **OTClient Redemption's cavebot**, save the `.cfg`, then
**drag the file onto `tools/cfg_importer/convert_cfg.py`** — it classifies the
file, infers the name / level / town, writes the authored CSV, validates it, and
copies the cfg in so the import is reproducible from a clean clone.

```bash
python tools/cfg_importer/convert_cfg.py path/to/NewHunt.cfg   # import one cfg
python tools/cfg_importer/convert_cfg.py --dry-run             # validate, write nothing
python tools/cfg_importer/convert_cfg.py                       # re-run the manifest
```

No rebuild, no restart, no SQL: commit the CSV, pull on the server, `/cavebot
reload`. Per-script settings (town, level window, vocation mask, keep-distance,
`min_monsters`, enabled) live in `tools/cfg_importer/cfg_manifest.csv`. The
importer refuses malformed input rather than shipping a tree that would stop
every bot from activating — see
[BOT_SYSTEM_DOCS.md §6c](data/scripts/lib/BOT_SYSTEM_DOCS.md) for the full
model and the five refusal checks.

---

## License & credits

GPL-2.0 (inherited from Canary) — see [LICENSE](LICENSE). Full attribution for
every bundled or derived asset is in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

### The community waypoint scripts

**This project would not exist without people publishing their hunt routes for
free.** A large share of the 353 hunt scripts and the city-navigation routes here
began life as publicly shared cavebot waypoint scripts — posted on OTServ and
Tibia forums, collected in public script repositories, and handed around by
players who had every reason to keep them private and chose not to. We parsed and
transformed them onto this server's navigation model; the routes, the local
knowledge, and the sheer patience of walking every corridor to record them are
theirs.

To everyone who published a `.cfg`, a waypoint list, or a forum post explaining
how a spawn should be walked — including the **Gesior** Thais bot post that
seeded the earliest city routes — thank you. We are glad to pass the result back
to the community in the same spirit. If you recognise your work here and want
specific credit (or want it removed), please open an issue and we'll fix it.

### World Map page

- **The idea** comes from the AzerothCore / World-of-Warcraft emulator scene:
  [DustinsAzerothMap](https://github.com/DustinHendrickson/DustinsAzerothMap)
  (Dustin Hendrickson, 2024) and the
  [azerothcore/playermap](https://github.com/azerothcore/playermap) module it
  fixes (originally by Dmitry Koterov, later maintained by Helias). We took the
  approach — poll the position columns the core already persists and plot them
  over a static map — not any code; the implementation here is our own.
- **The Overview artwork** is the world map image from
  [tibia.com](https://www.tibia.com/), © CipSoft GmbH. It is **not redistributed
  in this repository** — you supply it yourself when installing the page. Tibia
  and the Tibia map artwork are trademarks/property of CipSoft GmbH.
- **The per-floor map renders** are
  [tibia-map-data](https://github.com/tibiamaps/tibia-map-data) (MIT) from the
  [tibiamaps.io](https://tibiamaps.io/) project, whose published bounds also gave
  us an exact 1 px = 1 tile coordinate mapping. Thanks for making both the data
  and the projection public.
- Map rendering uses [Leaflet](https://leafletjs.com) (BSD-2-Clause).

### Other bundled data

- **Market prices** derived in part from the Tibia community wiki
  (`tibia.fandom.com`), CC BY-SA 3.0 — shared back under the same terms.
- **House NPCs and decoration items** credited to **Gunzodus** (community content).
- **Bot behaviour ideas** (condition cures, fighting back against monsters outside a hunt, a data-only
  reload and a reset command) were modelled on the bot system of the **Deletera** server. Thanks to its
  developers.

- **The Tibia 15.40 world map** is the work of **Majesty** (OTServBR-Global). 759 tiles of one cave keep the state of
  upstream's 3.7.1 map, because a 15.32 client does not know the items that are there in 15.40.

### Upstream

Built on the upstream [Canary](https://github.com/opentibiabr/canary) server.
Thanks to the Canary contributors and community
([Discord](https://discord.gg/gvTj5sh9Mp)), and to the
[OTClient Redemption](https://github.com/opentibiabr/otclient) project, whose
cavebot is what makes recording new routes for this server practical. Many of the newer features were first built for
[Crystal Server](https://github.com/zimbadev/crystalserver) in
[crystal-bots-with-cast](https://github.com/1LineAtaTime/crystal-bots-with-cast); the commits keep their authors.
