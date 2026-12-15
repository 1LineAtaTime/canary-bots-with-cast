# Docker Configuration & Container Definitions (`docker`)

## Overview
Contains Dockerfiles (`Dockerfile.x86`, `Dockerfile.arm`, `Dockerfile.dev`), `docker-compose.yml`, quickstart launcher scripts (`up.sh`, `up.ps1`), the Lua configuration mutator script (`config.sh`), quickstart MyAAC image (`./quickstart/myaac`), and container startup/seed scripts (`./data`).

## Interface
- `[Dockerfile.x86:build]` / `[Dockerfile.arm:build]` / `[Dockerfile.dev:build]` / `[docker-compose.yml:services]` — Multi-stage container builds packaging `/canary/canary`, `/canary/libbot_engine.so`, and `/canary/database/bots` alongside datapacks and `schema.sql`.
- `[up.sh]` / `[up.ps1]` — POSIX shell and PowerShell quickstart launchers that verify Docker/Compose/OpenSSL, initialize `docker/.env` from `.env.dist`, create or preserve the deployment RSA key, export its public PEM, and start the Compose quickstart stack (supporting `--NoBuild`/`NO_BUILD`, `--SkipCleanup`/`SKIP_CLEANUP`, and `--Lan`/`LAN`).
- `[config.sh:substitute_lua_variable]` — `substitute_lua_variable(variable_name, new_value)` rewrites `variable_name = ...` assignments in `$lua_file` (preserving unquoted booleans/integers and quoting strings).
- `[config.sh:get_named_arg]` — `get_named_arg(arg_name, "$@")` extracts `--file` (default `"config.lua"`) and `--env` (default `".env"`) CLI arguments.
- `[config.sh:verify_file]` — `verify_file(path, label)` verifies that the target `.env` and `.lua` files exist before processing.
- Environment key mappings (`[config.sh:59]`): maps `MYSQL_HOST` -> `mysqlHost`, `MYSQL_DBNAME` -> `mysqlDatabase`, `MYSQL_USER` -> `mysqlUser`, `MYSQL_PASS` -> `mysqlPass`, `SERVER_NAME` -> `serverName`, `SERVER_IP` -> `ip`, `SERVER_PORT` -> `gameProtocolPort`, and passes through any other non-comment key in `$env_file` or positional key/value pairs (`[config.sh:89]`).
- Subdirectories:
  - `data`: [`./data/README.md`](./data/README.md) — Container startup entrypoint (`start.sh`) and test account/player SQL seeds.
  - `quickstart/myaac`: [`./quickstart/myaac/README.md`](./quickstart/myaac/README.md) — Quickstart MyAAC 2.x website/admin container build and bootstrap scripts.
- Additional documentation: [`./DOCKER.md`](./DOCKER.md).

## Invariants
- `[Dockerfile.x86]`, `[Dockerfile.arm]`, `[Dockerfile.dev]` configure the private NuGet vcpkg binary cache only when `/run/secrets/github_token`, `VCPKG_FEED_URL`, and `VCPKG_FEED_USERNAME` are all present, allowing generic public builds without a private package feed.
- Runtime images contain no RSA private key; `docker-compose.yml` mounts the deployment-specific `CANARY_RSA_KEY_PATH` read-only at `/canary/key.pem`.
- `[Dockerfile.arm]` pins `--triplet=arm64-linux --host-triplet=arm64-linux` for `vcpkg install` and `-DVCPKG_HOST_TRIPLET=arm64-linux -DVCPKG_TARGET_TRIPLET=arm64-linux` for CMake configuration.
- `[config.sh:45]` exits with code `1` if either `$env_file` (default `.env`) or `$lua_file` (default `config.lua`) does not exist on disk.
- `[config.sh:89]` expects positional overrides as alternating `variable_name` `new_value` pairs.

## Side Effects
- `[up.sh]` / `[up.ps1]` create `docker/secrets/canary-rsa-key.pem` only when absent and refresh `canary-rsa-public.pem` from the preserved private key.
- `[config.sh:12]` writes `$lua_file.tmp` and overwrites `$lua_file` via `mv` for every variable read from `$env_file` and positional CLI arguments.

## Verification
- From the repository root, run `bash -n docker/config.sh` and [validate the Compose file](DOCKER.md#validate-the-compose-file).
