# deployment

## Overview
Intermediate blueprint grouping and organizing subdirectories under `deployment`.

## Subdirectories & Boundaries
- `brain`: [`./brain/README.md`](./brain/README.md) - Component package and sub-system contract for brain.
- `browser`: [legacy protocol 1500 browser build](browser/README.md).
- `client`: [`./client/README.md`](./client/README.md) - Client setup and patching instructions for `@cast` / `@livestream` compatibility.
- `core-qa`: [`./core-qa/README.md`](./core-qa/README.md) - Component package and sub-system contract for core-qa.
- `eve`: [Eve Tibia](eve/README.md) - Independent, read-only service for operations, bot episodes and CI.
- `otclient_mods`: [`./otclient_mods/README.md`](./otclient_mods/README.md) - Component package and sub-system contract for otclient_mods.
- `web`: [`./web/README.md`](./web/README.md) - Component package and sub-system contract for web.
- `windows`: [`./windows/README.md`](./windows/README.md) - Read-only Windows host status check (`canary-status.py`) for the `canary-bots-wsl` Compose stack.
- `wsl`: [15.25 operations](wsl/README.md), [Observatório](wsl/README.md#observatório-canary), and [optional Lens traces](wsl/README.md#telemetria-opcional-com-lens).

## Install Canary with bots and cast

This fork's current branch is `main` and uses OTClient Redemption 4.2, protocol
`1525`, and the
[upstream v3.6.1 map](https://github.com/opentibiabr/canary/releases/download/v3.6.1/otservbr.otbm).
Use a fresh MariaDB database for a new installation. The examples assume an
Ubuntu 24.04 x64 host and a local game.

1. Clone the fork. Install the compiler, CMake, Ninja, and vcpkg as described
   in the [Linux compiler guide](../docs/building/ubuntu.md). Use the
   [local validation preset](../docs/building/local-validation.md) for tests.
   ```bash
   git clone --branch main https://github.com/dandpb/canary-bots-with-cast.git
   cd canary-bots-with-cast
   cmake --preset linux-release -DTOGGLE_BIN_FOLDER=ON
   cmake --build --preset linux-release --target canary bot_engine --parallel 3
   cp build/linux-release/bin/{canary,libbot_engine.so} .
   ```
2. Create the database and application user on your MariaDB server. Import
   `schema.sql` before running the [bot seed import](../database/bots/README.md).
   Keep the database password in your protected client configuration or enter it
   interactively. Provision an account through MyAAC.
3. Copy `config.lua.dist` to `config.lua`. Set the `mysql*` keys, the address
   advertised to clients (`ip`), and `botPlayersOnline = 10` in its only
   assignment. Keep the server and bot engine from step 1 together. Place the
   v3.6.1 file at `data-otservbr-global/world/otservbr.otbm`. Generate a unique
   protocol key, keep the private file on the server, and install only the
   matching public PEM in each client before running `./canary`:
   ```bash
   openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:1024 -out key.pem
   chmod 600 key.pem
   openssl pkey -in key.pem -pubout -out canary-rsa-public.pem
   ```
4. Run [login-server](https://github.com/opentibiabr/login-server) against the
   same database and configure a regular client to use its `/login` endpoint.
   If you also want cast, install the fork's `login.php` in
   [MyAAC](web/README.md). Set the client to protocol 1525 and switch HTTP
   endpoints as described in the [client guide](client/README.md).

### Upgrade an existing installation

Stop the game and take a backup. Verify the upgrade on a restored copy first.
For a 15.00 install, refresh the bot table definitions with
`00_bot_schema.sql` and apply `16_runtime_compatibility.sql` before starting
the new binary. Apply
[the `saved_at` compatibility migration](../database/bots/24_bot_state_persistence_saved_at.sql)
if the older database lacks that column. For volumes without
`bot_hunt_danger`, apply [migration 25](../database/bots/25_bot_hunt_danger.sql)
and [verify the restored zones](wsl/README.md#zonas-de-perigo-aprendidas)
before starting the server. Follow the
[database guide](../database/bots/README.md) for the remaining idempotent updates. Preserve existing account,
character, house and market data by keeping the fresh seed archive out of the
upgrade.

Deploy the matching binary, engine, and full datapack, including
`data/migrations/`; replace an existing 15.00 map with v3.6.1. Keep your
`config.lua` and reconcile it with the current template. Replace any previously
published default `key.pem` with a new deployment key and pin its public key in
every client. Reset passwords and invalidate reusable session material that may
have crossed the old shared-key handshake. For a local transfer,
restore a separate copy of the database, then verify a login, logout, and the
saved character position. Roll back with the old runtime **and** the database
backup taken before the upgrade.

### Local Docker stack

Use a separate Compose project for an empty test database. This uses the
same source for both game binaries, the base quickstart's HTTP account login,
and the fork's MyAAC viewer endpoint.

From the repository root:

```sh
mkdir -p docker/secrets
test -f docker/secrets/canary-rsa-key.pem || \
  openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:1024 -out docker/secrets/canary-rsa-key.pem
chmod 600 docker/secrets/canary-rsa-key.pem
openssl pkey -in docker/secrets/canary-rsa-key.pem -pubout -out docker/secrets/canary-rsa-public.pem
docker build -f docker/Dockerfile.x86 -t canary-bots:local .
docker compose -p canary-bots-local -f docker/docker-compose.yml -f docker/compose.bots.yml config --quiet
docker compose -p canary-bots-local -f docker/docker-compose.yml -f docker/compose.bots.yml up -d --build
docker compose -p canary-bots-local -f docker/docker-compose.yml -f docker/compose.bots.yml logs -f server
```

- Regular login uses `http://127.0.0.1:8088/login`. MyAAC's website is on port
  8080. For viewers, use `http://127.0.0.1:8080/login.php`, account `@cast`, and
  an empty password when no operator access is needed.
- `CANARY_BOT_PLAYERS_ONLINE` defaults to 10 in the overlay. Check the load
  count, then compare the cast list with `SELECT COUNT(*) FROM bot_active_players`.
  Select a bot and observe movement before and after a reload for two minutes
  each. The list includes suspended bots and opens a camera by waking them.
- To use a differently tagged image built from the same checkout, set
  `CANARY_BOTS_IMAGE`. Keep a separate Compose project or explicitly choose
  unused ports if another stack already runs on this host.
- Stop the stack with the same Compose arguments and `down`. The database
  volume remains available for the next start.

The [upstream-style quickstart](../docker/DOCKER.md) uses a different default
image and omits the viewer endpoint. The [WSL guide](wsl/README.md) covers the
separate supervised deployment, and the
[ARM64 example](INSTALLATION_COMPATIBILITY.md) covers AMD64 emulation.
