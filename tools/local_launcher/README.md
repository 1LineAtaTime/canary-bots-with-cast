# Local launcher (Windows) — #482

One double-click to play: **`Start Canary Local.cmd`**.

- If the remote server (the LXC, `127.0.0.1`) answers, only the game client starts, pointed at it.
- If it does not (laptop away from home, LXC down), a **private local stack** starts on this PC, in
  order, each step checked before the next: MariaDB → (first run: database import) → login endpoint
  → `canary.exe` (waits for `Canary server online!`) → game client.
- Close the game and the launcher stops everything in reverse order (canary gets Ctrl+Break, which
  saves players and bots like a normal shutdown). Restarting the client within 10 s keeps the
  server up.

The installed client is never modified, and the local server never talks to a remote database.

## Two ways to run it

1. **Portable package (for another PC).** One folder, no git, no build tools: copy it, double-click
   `Start Canary Local.cmd` at its root. Made on the build PC with `New-LocalPackage.ps1` (below).
   It **updates itself** (see *Self-update*).
2. **From this repository checkout** (the dev PC). Uses the checkout's data and a `canary.exe` you
   built. No self-update: `git pull` + rebuild.

### Making the portable package

```powershell
# canary.exe built from this checkout (Windows build, .claude/CLAUDE.md), server profile = the LXC's config.lua
.\tools\local_launcher\New-LocalPackage.ps1 -CanaryExe <build>\bin\canary.exe -ProfileConfig <lxc config.lua> -OutDir E:\TibiaCanary\CanaryLocal -Zip
```

`config.lua` in the package is the profile given (so the local server plays exactly like the LXC),
scrubbed: database credentials, `ip`, the Discord webhook and the cast operator password are
replaced, and the script refuses if any private IP or password-looking value is left. At every
start the launcher points it at the local database and ports anyway. The map is included (~180 MB)
unless `-NoMap`.

### Self-update (package only)

On every local start (and with `-Update`), the launcher asks GitHub for the auto-built release
`update.repo` / `update.tag` (default `1LineAtaTime/canary-bots-with-cast` / `ci-beta`, rebuilt
daily when the `beta` branch moves). When the release's commit is **newer** than this package's
`BUILD_INFO`, it downloads `*-win64.zip` (canary.exe) and `*-runtime.tar.gz` (the matching data),
checks both against `SHA256SUMS.txt`, and installs them together, so the exe and its data are
always the same commit. Kept: `config.lua`, the map, `local-server\` (your database). The replaced
build goes to `local-server\previous\`. No network, a failed download or a bad checksum: the
current build is kept and the launcher goes on. `update.enabled = false` turns it off.

The public `ci-beta` build is cut from the `beta` branch, which only moves when the project exports
to it, so a package built from private `main` stays on its own build until a newer beta exists. A
newer build does not re-import the database: new bot SQL needs `-Reprovision` (drops local progress).

### The server keeps running like the LXC

The local server has the LXC's settings, including the 06:00 server save. When canary exits on its
own (server save, `/closeserver`, a crash) while you play, the launcher starts it again after 5 s, as
systemd does on the LXC (at most `local.maxRestarts` = 5 times per session).

## What you need on the PC (checkout mode)

| Piece | Where it comes from |
|---|---|
| This repository (checkout) | `git clone` — the launcher uses its `data*` folders, `config.lua`, `schema.sql`, `database/bots/` |
| `canary.exe` | Build it (below) or copy a build into `local-server\bin\canary.exe` |
| Map `data-otservbr-global\world\otservbr.otbm` | Gitignored; if missing canary downloads it on first start (~180 MB) |
| MariaDB | Downloaded automatically on first local run: 11.4.4 winx64 ZIP, sha256-checked (`launcher.config.json`) |
| OTClient Redemption | The usual install (`%ProgramFiles(x86)%\TibiaOTClient-Redemption`); set `client.dir` if it lives elsewhere |
| Windows PowerShell 5.1 | Built into Windows. No admin rights, no services, no PHP, no Python |

### Building canary.exe

See `.claude/CLAUDE.md` → *Windows Build*: `cmake --preset windows-release` (VS 2022 needs a
`CMakeUserPresets.json` overriding `VCPKG_PLATFORM_TOOLSET` to `v143`), then
`cmake --build <build dir>`. The launcher looks for `canary.exe` in, in order: `local.canaryExe`,
`local-server\bin\canary.exe`, `build\windows-release[-v143]\bin\canary.exe`.

## First local run

1. Takes longer: MariaDB download (~90 MB), datadir init, import of `schema.sql` + the bot data
   (`database/bots/*.sql` in the order of `database/bots/import.sh`; ~1-3 min), then the map load.
2. Log in with the seeded admin account **`@god` / `god12345`** (the GOD character). Bots: as many as `config.lua` says
   (the LXC's 500); `local.botPlayersOnline` overrides it.
3. Later runs skip the download and the import (`local-server\state.json` records them). A failed
   import is dropped and retried on the next run.

## Switches

```
Start-CanaryLocal.ps1                 auto (remote if reachable, else local)
Start-CanaryLocal.ps1 -Mode Local     always the local stack (e.g. to play offline on purpose)
Start-CanaryLocal.ps1 -Mode Remote    client only, against the remote server
Start-CanaryLocal.ps1 -Check          dry run: decision, paths, free ports; starts nothing
Start-CanaryLocal.ps1 -NoClient       server stack only; Enter stops it (-RunSeconds N: stop after N s)
Start-CanaryLocal.ps1 -Stop           stop a stack a closed/crashed launcher window left running
Start-CanaryLocal.ps1 -Reprovision    drop + re-import the local database (asks for YES)
Start-CanaryLocal.ps1 -Update         package only: install a newer release build now, start nothing
```

The `.cmd` passes its arguments through, e.g. `"Start Canary Local.cmd" -Mode Local`.

## Settings

`launcher.config.json` holds the defaults (committed). Put machine-specific changes in
**`launcher.local.json`** next to it (gitignored, same shape, only the keys you change), e.g.:

```json
{ "mode": "Local", "local": { "botPlayersOnline": 400, "dbPort": 3317 },
  "client": { "dir": "D:\\Games\\TibiaOTClient-Redemption" } }
```

| Key | Default | Meaning |
|---|---|---|
| `mode` | `Auto` | `Auto` / `Local` / `Remote` |
| `remote.probeHost`, `remote.probePorts` | `127.0.0.1`, `[80, 7172]` | all must answer for Auto to choose remote |
| `local.root` | `local-server` | runtime folder (relative = inside the repo; gitignored) |
| `local.database` | `canary_local` | local DB name; `canary` / `canary_1525_port` are refused |
| `local.dbPort`, `loginPort`, `gamePort`, `httpPort` | 3316, 7171, 7172, 8480 | all bound to 127.0.0.1 |
| `local.botPlayersOnline` | 0 | 0 = as `config.lua` says (same as the LXC); a number overrides it |
| `local.configOverrides` | none | any `config.lua` key = value |
| `local.maxRestarts` | 5 | restarts of canary per session after it stops on its own |
| `update.enabled`, `update.repo`, `update.tag` | true, `1LineAtaTime/canary-bots-with-cast`, `ci-beta` | package self-update source |

## Folder layout (`local-server\`, never committed)

```
local-server\
  mariadb\        the ZIP and its extraction
  db\             MariaDB datadir + my.ini (127.0.0.1 only)
  run\            canary.exe copy, generated config.lua, key.pem, junctions -> repo data dirs
  client\         generated init.lua + junctions -> the client's data / modules / mods
  logs\           launcher_*.log (transcript), canary_*.log, mariadb.err.log, login_service.log
  state.json      generated DB root password + provisioning marker
  pids.json       processes of the running stack (for -Stop and crash recovery)
```

## Safety rules (enforced)

- The generated `run\config.lua` must say `mysqlHost = "127.0.0.1"`, the local port and a database
  that is not `canary` / `canary_1525_port`, or canary is not started.
- MariaDB listens on 127.0.0.1 only, with a random root password generated on first run.
- The launcher only stops processes it started (`pids.json`, verified against the run folder);
  other local test rigs with their own `canary.exe` are left alone.
- Background processes run hidden; only the launcher window and the game client are visible.

## Logging in: how the login endpoint works

Protocol 13+ clients log in over HTTP (`login.php`), not on the game port. Locally,
`login_service.ps1` answers those requests on `http://127.0.0.1:<httpPort>/login.php` from the
local database (account email or name + SHA1 password → character list; `@cast` lists the bots for
spectating). The game server then checks the same credentials itself (`authType = "password"`).

The client is started from its install folder with the working directory set to
`local-server\client\`, whose `init.lua` is a copy of the client's own with the server list replaced
(OTClient uses the working directory as its data root when it finds an `init.lua` there). Hotkeys
and settings stay in the client's usual `%APPDATA%` folder.

## Troubleshooting

- *"port … is in use by …"*: another program (or another test server) uses it; change the port in
  `launcher.local.json`.
- *Server still running after closing the launcher window*: run the launcher again (it stops the
  leftovers first) or `-Stop`.
- Logs: `local-server\logs\`.
