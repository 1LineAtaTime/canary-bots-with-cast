# Canary-specific guidance

The global Git, commit, PR, C++ header, exception, and documentation policies apply. This file only records Canary-specific gates.

## Delivery

- Commit scoped changes on a branch, push it to the remote and open a pull request into `main`. Merge only after review, required approvals and checks on the up-to-date revision. For an authorized deployment, build the merged remote `main` revision, verify it on the pilot and check the effective revision after rollout.

## Recurring Defect Prevention

- Publish map towns only after all maps load, in a checked InnoDB transaction before startup events. Never truncate and refill the catalog from Lua. Test duplicate-key rollback and compare every ID, name and temple coordinate against the loaded map on restart.
- For a reusable defect, inspect analogous paths by behavior and ownership, fix confirmed siblings atomically, and keep the audit proportional; do not turn a one-off into a speculative refactor.
- Decide whether tooling makes recurrence impossible. If not, add a narrow rule to the nearest `AGENTS.md` that states the unsafe pattern, required alternative, and validation rather than incident history.
- Prefer enforceable safeguards—types, helpers, static checks, architecture docs, or focused tests—especially for lifetime, arithmetic, identity, ownership, bounds, and cancellation escapes.
- Bot administrative verb passthroughs must not authorize a GM account or an access-enabled group independently. Require both a God-level account and group access at the shared verb boundary, and statically check every allowed and denied credential combination.
- For attacker-controlled packet collection counts, validate the count against `NetworkMessage::getUnreadBytes()` and the fixed encoded element width before iteration or mutation. Iterate with a wider size type and a zero-based exclusive bound; validate zero, largest valid, oversized, and truncated payloads.
- Never commit or copy protocol RSA private keys or fallback factors into runtime images. Provision a deployment-specific `key.pem` through a read-only secret mount, fail startup when it is absent or invalid, and keep known private material confined to test fixtures.

- Require an expiring, single-use grant for each worker gateway call after budget reservation. Bind it to the endpoint, policy and exact wire body. Check concurrent replay and SDK serialization offline.

- For autonomous retreat recovery, measure displacement on the live player, keep required interactions and transport boundaries intact, and commit a new waypoint only after a native path succeeds. Test stationary queue consumption, deferred searches and actual floor changes.

## Combat, Currency, and Catalog Validation

- Combat transformations must read and write the matching damage component; never use a primary amount to calculate a secondary result or overwrite an already computed primary result. Validate unequal components, secondary-only effects, and both components together.
- Validate player-entered money as finite, positive, integral, and within the accepted range before monetary bindings or mutations. Exercise rejected values and successful operations; preserve explicitly supported nonnumeric commands such as `all`.
- Game Store offer IDs must match the advertised registered item, mount, or outfit, and quantity fields must match the purchase handler's `count` or `charges` contract. Validate the real catalog through delivery helpers against the relevant registrations; XML absence alone does not prove an asset-backed item invalid.

## Deferred Callback Lifetime Safety

- Assume scheduled, deferred, timer, and worker callbacks can outlive their source object or state.
- Never capture raw `this`, references, iterators, or mutable-container pointers across that boundary. Use immutable values plus `std::weak_ptr` or re-resolvable identity validated with the original identity, generation, epoch, or session token.
- Removal, replacement, reload, or reinterpretation must cancel pending work or advance a checked generation. Callback-owning types are non-movable unless moving cancels or safely rebinds every event.
- Use bounded arithmetic for intervals; stale work must become a no-op before gameplay, Lua, combat, movement, persistence, or client output. Cover destroyed/replaced owners, reused IDs, shutdown, and ownership transfer where practical.

## Static Ownership Lifetime Safety

- Never rely on cross-translation-unit static destruction order for caches, registries, or other global owners of gameplay objects. Prefer runtime-owned state; when global ownership is unavoidable, provide an explicit idempotent drain during controlled shutdown.
- Stop and join every producer and consumer before draining global ownership, and release retained objects while all services their destructors may access are still alive. Validate shutdown with retained entries and lifetime instrumentation where practical.

## Anonymous Streaming Admission

- Anonymous cast paths must enforce enablement before enumeration, then atomically reserve global and per-source capacity on the dispatcher before wake, load, initialization, or viewer attachment; release reservations on every terminal path.
- Bound viewer-triggered wakes and session lifetime independently of client activity, and validate that disabled or over-budget requests cannot wake a subject while an admitted viewer still receives the normal camera path.

## Deployment and documentation

- For 15.25 installation, migrations, or rollback, read the [deployment guide](deployment/README.md) and [database upgrade notes](database/bots/README.md#schema-and-migration-versions).
- For WSL operation, read the [runbook](deployment/wsl/README.md). Use the [Observatório](deployment/wsl/README.md#observatório-canary) for read-only checks. Use the [Lens profile](deployment/wsl/README.md#telemetria-opcional-com-lens) only for a requested trace collection.
- For Brain configuration, read the [worker guide](deployment/brain/README.md), including its awake autonomy and benchmark boundaries. For protocol selection, HTTP login, casts, or audio, read the [client guide](deployment/client/README.md).

## Canary build discipline

- Before an authorized local build, read `docs/building/local-validation.md`; its maintained entry-point, environment, preset, cache, and MSVC Ninja workflow is mandatory.
- C++ source/header additions, removals, and renames must update every maintained entry: the relevant CMake list, server `vcproj/canary.vcxproj`, and test CMake list when applicable.

### MSVC Ninja dependency tracking

- Before configuring, repairing, or auditing an MSVC Ninja build, read `docs/building/local-validation.md#msvc-ninja-dependency-tracking`. Its code-page, launcher, dependency-log, and concurrency rules remain mandatory.

## Precompiled Header Policy

- `src/pch.hpp` owns broad shared standard includes; do not duplicate an unguarded PCH include.
- Headers must declare their public dependencies. When a source needs a PCH-provided include without PCH, guard it with `#ifndef USE_PRECOMPILED_HEADERS`; add broad includes to the PCH with the same local fallback.

## Lua Shared Userdata Gate

- Before changing `std::shared_ptr` Lua userdata, read `docs/systems/lua-shared-userdata.md` and use its typed trait, registration, and push helpers.
- Never combine shared `pushUserdata` with a manual metatable, use a weak metatable for shared userdata, or wrap a borrowed object without a no-op deleter. Run the document's two `rg` checks and investigate every match.

## Docker Quickstart Policy

- For quickstart changes, read `docs/docker/quickstart-for-beginners.md` and `docker/DOCKER.md`; keep CI/build, development, and user quickstart responsibilities separate.
- The default client path is `login-server` at `http://localhost:8088/login`, never MyAAC `login.php`. MyAAC remains website/admin-only, uses `slawkens/myaac` `2.x`, and keeps `http://localhost:8080`; public config stays `CANARY_*`, and the quickstart uses the published Canary runtime image.
