# Optional intelligent party companions

Start with the [Portuguese initial setup guide](SETUP.pt-BR.md) for WSL, the LiteLLM dashboard, named OpenAI/Gemini credentials, model routes, the shared ledger and an offline replay check. [Playing](#playing) documents the available `/brain` command. [Guia do Jogador](GUIA_DO_JOGADOR.md) describes the proposed `/guia` command. See [Replay and gameplay benchmarks](REPLAY.md) for recording, running and exporting, and [Replay Visual](REPLAY_VISUAL.pt-BR.md) for packet replay and video export.

The planned M5 uses the [admission wrapper and offline evidence report](tools/M5_PILOT.md), with frozen source/input hashes and the existing canonical ledger. Integration of these tools does not approve a fixture or authorize a paid campaign.

Implements [issue #1](https://github.com/dandpb/canary-bots-with-cast/issues/1) for one to three explicitly selected native bots. A rotating pool can offer autonomous objectives to other awake bots. The feature is disabled when `data/bot/brain.json` is absent. Other bots retain their existing engine.

The C++ engine owns gameplay and projects live observations. The default direct OpenAI configuration calls GPT-6 Luna: Decisions selects an offered action; Responses interprets Portuguese requests and proposes objectives. The optional `provider: "litellm"` configuration uses explicit gateway routes (`gateway` and optional split `responses_gateway`, with `decision_api: "decisions" | "responses"` and `reasoning: true | false`), supporting OpenAI, Gemini, and Gemini Decision 1 via the [gateway profiles](gateway/README.md). Neither path receives administrative commands or database credentials. Movement, attacks, cooldowns and emergency healing remain local.

Subpackages: [`src/README.md`](src/README.md) / [`src/canary_brain/README.md`](src/canary_brain/README.md) (Python worker, replay/visual-replay CLI, supervision & reward-aware hiatus), [`gateway/README.md`](gateway/README.md) (LiteLLM & Gemini Decisions Docker/config templates), [`tools/README.md`](tools/README.md) (M5 qualification, smoke runners, and Jev experiments), and [`evidence/README.md`](evidence/README.md) (archived M5 and qualification evidence runs).

## Playing

Invite a selected companion into your normal party, using the existing `/party` interface. Speak privately to its character, speak nearby, or use `/brain <request>` (also works when typed in a party channel). Examples:

- `/brain fique aqui por um momento`
- `/brain vamos comprar poções antes da próxima hunt`
- `/brain planeje uma hunt diferente, adequada à nossa party`
- `/brain siga comigo`

The actual human party leader sets objectives. Everyone else can converse and suggest. An optional autonomous explorer accepts objectives from any real player when outside a human party; see below. Leadership transfer, logout, death, floor changes, lost candidates and expired actions are checked again by the server. Raw party-channel chat is not intercepted by the hot-loadable library; use `/brain` for that channel.

Replies describe proposals. Completion is recorded only after a matching server outcome. Long hunts use authored routes; the human leader must follow the guide. The guide waits when separated by more than six tiles. Resupply buys ordinary health/mana potions through the NPC callback, verifies increased inventory and walks back. An unavailable route, shop, funds or capacity can cause a truthful failure.

## Architecture and limits

```text
game dispatcher → bounded observation → private Unix datagram socket → Python worker
game validator ← versioned intent     ← offered choice / strict function call
game outcome   → durable episode      → reward / contextual preferences
```

- Protocol version 1, up to three fixed pilots, 32 candidates, 12 visible monsters, eight messages per bot.
- Snapshots publish at most four times per second. Publication does not imply a model call.
- At most one Decisions request per bot and one Responses request globally. Threat/action changes trigger decisions; unchanged states have a sixty-second interval. Useful ongoing objectives suppress ambient replacement.
- Local bridge reads drain at most twelve datagrams per tick, each at most 32 KiB. The server never waits for the network, SQLite or a provider.
- Tactical answers retain the original server deadline. Target preferences last at most one second. Native combat remains available when the answer arrives too late.
- A five-second worker lease releases objective ownership on failure. Invited companions finish the native rendezvous before acquiring model objective ownership. Stable action identifiers support bounded retransmission and outcome queries; they do not restart an acknowledged objective.
- Responses uses `low` effort for routine requests; explicit planning/strategy requests may use `max`, with a ten-minute per-bot cooldown, 4,096 output-token allowance and 45-second request deadline. Planning cannot occupy Decisions slots.
- Multi-step requests have at most three objective steps and stop after two failures. Each submitted step needs a matching terminal server result before replanning against fresh eligible candidates. One correlated `function_call_output` reflection may follow a human-requested step.
- The Observatório counts completed actions from episode results. In `plan_history`, `phase` and `reason` explain why planning stopped. A request for clarification, a blocked submission or the step limit can leave part of a request outstanding. Older workers could record `phase=completed` when they submitted no next action. Check the individual episode receipts to establish which steps actually ran.
- Learning is a contextual bandit, **not model-weight training**. Context includes level band, vocation, party size, floor and region. Counts, recency-weighted rewards, recent choices and checkpoints persist. Exploration defaults to 15%, configurable from 5% to 50%, over eligible hunts only. Three identical consecutive choices are the limit when alternatives exist. Explicit leader orders bypass exploration.
- Policy updates use only validated terminal outcomes. Target choices, idle holds, cancellations, provider outages and hibernation cannot earn hunt rewards. Factual episodes and fallible model reflections are labelled separately.
- `learning: false` records evidence without letting learned preferences change selection for ordinary companions. Keep this setting until their pilot acceptance checks pass. The explicitly configured autonomous explorer has its own always-enabled learning policy.

### Autonomy for awake bots

Set `"awake_autonomy": true` and the same `"max_awake_bots"` in both the game and worker JSON files. The default pool has six slots, configurable from one to ten. The game gives living, awake solo bots a turn when they have no native hunt, travel, or party assembly in progress. They keep their normal hibernation rules and continue their native routine between accepted objectives. The fixed explorer and human-led companions continue to use their existing controls. A deployment with only the rotating pool can use `"bots": []` and omit `"autonomous_bot"`.

Set `"awake_autonomy_percent"` in the game JSON to a whole number from 0 to 100. It selects a stable share of bot GUIDs before checking who is awake. Raising the value keeps the previous cohort eligible. The value defaults to 100 when omitted. A value of 0 stops rotating admissions. The slot limit still controls how many cohort members can run at once.

Set `"autonomous_native_fallback": true` in the game JSON to keep the configured `"autonomous_bot"` awake in active mode, including while the worker is offline. The explorer uses the native routine whenever the Brain has no running objective. The Brain can select a new hunt or resupply when the explorer is free of native work.

The worker uses server-offered hunts, resupply and emergency retreats. Only choices with multiple useful options may call the model. New ambient model decisions share a single interval across the pool, set by `"awake_model_interval_seconds"` in the worker JSON and defaulting to 15 seconds (accepted range 5–300). The local policy uses confirmed outcomes to choose among hunts when the model is limited or unavailable. The existing spending ledger also applies. The rotating pool is incompatible with benchmark recording or benchmark supervision. Set `"mode": "shadow"` in both files to observe proposals before allowing objectives to run.

### Storage decision

The worker uses its **own private SQLite file**, with schema version 1, WAL and short transactions. It creates no game MySQL tables and has no game database credentials. This keeps its accounting/experiments outside Canary's KV and character persistence. Atomic episode closure and policy updates prevent duplicate learning after restart. Policy rollback/forgetting cannot remove the spending ledger or change inventory. Back up the worker state while stopped, or use SQLite's backup API; copying only a live WAL database file is insufficient.

The optional `budget_file` shares one accounting database across isolated evaluation workers and production, while their `state_file` values remain distinct. All real-model tools must use that shared ledger.

### Reading outcomes and spending in the Observatório

Open `/monitor#brain` and select a period. The task breakdown counts retained episodes by start time. Completion uses completed and failed attempts only. The score averages eligible terminal rewards, including zero. A failed attempt can have a positive score. Other states remain visible. The latest 40 rows are a detail view. A partial-history warning means that the requested period may extend beyond the retained sample.

Settled costs and open reservations are global to the selected period. The monthly balance subtracts current-month charges and all open reserves, including the older amount shown separately. There is no reliable per-task price. The WSL collector reads `snapshot-sources.json` generated by `monitor-population.py --prepare` from the worker configuration. Both source files must be inside the Brain state volume. Run preparation after changing the worker configuration and before starting the snapshot service. The HTTP service reads `--ledger` from that snapshot volume. Missing or stale ledger data displays “Gasto indisponível” while the game view remains usable. Verify `data.usage.available` before rollout.

The supervision page uses its own replay reader when present. Otherwise `CANARY_OPERATOR_REPLAY_PORT` selects a loopback reader (published port `8092` in WSL). An empty value disables the external shortcut.

## Installation

Build the server executable and `bot_engine` with the repository's normal CMake/vcpkg toolchain. The library architecture and dependency ABI must match the running **game binary**, even when the host is ARM64 and that binary runs under amd64 emulation. The Python worker runs on the host or in its own container. A Python update, library reload and executable deployment are separate operations; verify the revisions actually running.

```sh
# Configured Release build; Debug uses the canary-debug executable target.
cmake --build build --target canary bot_engine
python3 -m venv /opt/canary-brain/venv
/opt/canary-brain/venv/bin/pip install -r deployment/brain/requirements.lock
/opt/canary-brain/venv/bin/pip install --no-deps ./deployment/brain
```

Use `server.example.json`, `worker.example.json` and `canary-brain.service` as templates. Replace the sample GUIDs with existing bot character GUIDs; configurations must select the same bots and mode. Install the Lua `/brain` action and the updated `bot_system.lua` reload helper with the ordinary scripts deployment. Inventory persistence applies to the entire bot population, including Brain pilots. Reactivation, library reload and server restart preserve saved backpack contents and remaining charges. The engine provisions a starter backpack once for a new, unequipped bot.

Run game and worker under the same Unix identity. A root game process can also share its socket with the owner of the private runtime directory. Create the runtime/state directories with mode `0700`, and the credential file with `0600`; use a protected file containing `OPENAI_API_KEY=...`. Configure only its path. The key is never passed to the game, clients, prompts or logs.

For Docker, bind the socket directory at the **same absolute path** inside and outside the container: Unix sender addresses include the bound path. Example:

```yaml
volumes:
  - /run/canary-brain:/run/canary-brain
  - /etc/canary-brain/server.json:/canary/data/bot/brain.json:ro
```

By default the worker has no TCP listener. The optional operator console binds
to loopback; Docker deployments may bind inside the container with a
loopback-only published port. No Internet inbound port is required. Existing
client and cast ports are independent.

## Observatório Canary

The read-only monitor at **http://127.0.0.1:8092/monitor** combines the game population, the MyAAC roster and cast directory, the Brain ledger, and existing replay archives. It shows live Brain observations alongside saved map positions, with source labels. Brain charts use ledger requests and retained episodes, so changing the time window does not recover pruned episode records.

For Grizzle (65001), the overview and bot detail show the most recent full save confirmed in the current game process and the XP gained since that receipt. The host population collector publishes only the timestamps and XP from a successful `[ProgressSave]` record in `progress-65001.json`. Its read-only monitor uses the Docker UTC timestamp, displayed in São Paulo time. A gap in the bounded log feed or a sample over 45 seconds old invalidates the receipt. Pending XP remains unknown for stale Brain observations, samples before the confirmed save, or a lower live XP. A zero requires a fresh matching value. Update the installed WSL population script alongside the monitor image.

The map player lets you scrub recorded coordinates, select a floor, and replay observations from the monitor or an archived run. WSL keeps up to 24 hours of World Map samples and 4 hours of Brain observations in a dedicated monitor database. In a standalone setup, `--history PATH` opts into that persistent history. When a trajectory has gaps or floor changes, the map breaks its line. For full recorded events and comparison, open the existing replay viewer. For live game video, choose a character from the cast directory in OTClient using `@cast`.

The WSL monitor reads an atomic SQLite snapshot of the Brain state and mounts existing replay archives read-only. Its deployment and population feed are described in the [WSL monitor instructions](../wsl/README.md#observatório-canary).

**Aprendizados** shows the policy's accumulated score and update count per bot, action and context. The time filter applies to the retained rewarded episodes and groups them by episode start. A hunt needs three observations in the same context before its score can influence an eligible choice. Pass `--hunt-catalog PATH` for the game CSV's action names.

## Live supervision and conversation

The WSL deployment exposes the local console at **http://127.0.0.1:8091/**.
It monitors the autonomous explorer and controls it through the existing
server-offered actions. Installing or updating the console requires replacing
only the Python worker; the game process and casts can remain connected.
After installation, advice, route exclusions, pause/resume and recovery take
effect without rebuilding or restarting either process.

- **Conversar** answers questions using recent state, confirmed outcomes and
  conversation history. It cannot change the objective.
- **Orientar e agir** can propose an eligible objective. A changed world,
  objective generation, operator intervention or unavailable candidate prevents
  an old reply from issuing an order. The timeline reports native acceptance
  and completion separately from the model's words.
- **Guardar orientação** stores labelled operator advice in the worker's
  SQLite state, includes it in future decisions/conversation/strategy, and
  allows removal. It is contextual memory, not model-weight training or a
  fabricated reward. Native terminal results remain the only policy rewards.
- **Evitar rota atual** excludes the active hunt for 30 minutes. It affects
  future selection; use **Recuperar rota** to leave the current task. Exclusions
  expire automatically and may be removed early with **Liberar**.
- **Pausar** requests a normal hold and renews it while paused. **Atividade ao vivo** shows the objective in the latest game observation, even while the pause awaits confirmation. Native combat and emergency healing stay available. **Retomar** selects fresh eligible work.
- **Recuperar rota** cancels the blocked objective via a normal hold, waits for
  native acknowledgement and a new observation, then chooses another allowed
  hunt, resupply or retreat. The previous hunt is avoided temporarily. There
  are no teleports, Lua snippets, arbitrary coordinates or administrative
  commands in this interface.
- Automatic recovery requires five minutes without actual movement, XP or new
  defeats during a task that requires progress. It does not interrupt nearby
  combat or a character below 80% HP blindly. It waits at least ten minutes
  between recoveries and attempts at most two per hour. A missing acknowledgement
  stops recovery and leaves an explicit failure for operator review.
  A hunt that the native server fails after five minutes with no XP or defeats
  is also excluded temporarily, so the next decision does not immediately
  retry it. This is a confirmed unsuccessful hunt, not proof of a movement stall.
- **Unavailable hunts**. After a native `route_unavailable` or
  `floor_route_unavailable` failure, automatic solo supervision remembers
  that bot's hunt in that world for 300 seconds, matching the server's
  per-script cooldown. Other hunts remain available. Each deadline survives
  worker restarts independently. Party play and frozen memory bypass this
  filter. `allow_route` removes the worker restriction without forcing the
  server to offer the hunt. Operator exclusions retain their own deadlines.
- **Unavailable return route**: when a solo autonomous bot reports a native
  `return_route_unavailable` retreat failure, the worker suppresses that choice
  while the bot remains in the same world and floor, within
  three tiles of the failure and at 80% health or above. Low health and an
  explicit operator retry can bypass the suppression.
- **Solo retreat and arrival**. For a valid town temple, the planner tries the
  center and at most two distinct safe landing candidates, one plan per
  movement tick. After local failure, a nearby solo explorer with Earth
  access can try the registered Forgotten Knowledge return portal. The player
  walks onto the tile normally. The Lua event controls access and transport.
  The engine switches the destination to Thais only after observing the
  exact exit. The approach and the entrance step are each attempted once.
  Other transfers and the hunt admission filter are unchanged.
  A living solo explorer must be observed on the temple floor and within
  three tiles when the objective is at least five seconds old. A successful
  receipt carries `temple_reached`, live and temple coordinates, and separate
  numeric flags for arrival, protection zone and confirmed portal use. The
  monitor counts protected arrivals separately. A party still follows its
  leader and reports `party_rejoined`.
- **Reward-aware hunt hiatus** (`Supervisor.reward_hiatus`): for a solo bot under
  automatic supervision with unfrozen memory, a hunt with at least 8 learned
  samples in the current context and a mean reward `<= 0.25` receives a hiatus
  of 30 minutes to 2 hours. A mean reward `>= 0.5` clears the offense count.

Controls require a live autonomous bot outside a human party, active mode and
an observation no older than three seconds. Human party authority is unchanged.
The chart shows **live Player XP**, not necessarily the latest saved database
row. Objective defeat counters reset between tasks. The existing technical
monitor and native `brain status` still expose the route/waypoint diagnostics;
the console displays only telemetry available through the worker protocol.

The optional worker configuration is `operator_port: 8091` and
`operator_host: "127.0.0.1"`. WSL uses `operator_host: "0.0.0.0"` inside the
container with Compose publishing **127.0.0.1:8091:8091**. Preserve that host-side
binding. The console checks Host, Origin and a per-process same-origin request
token, has no CORS permission, and exposes no credentials. The worker still
has no game database credentials.

Automation clients may GET `/api/state`, then POST JSON to `/api/command` with
the returned `token` in `X-Operator-Token` and the matching local `Origin`.
Commands contain `bot`, `operation`, and only the operation's inputs:
`chat` (`text`, `act`), `note` (`text`), `forget_note` (`id`), `automatic`
(`enabled`), `allow_route` (`candidate`), or `pause`, `resume`, `recover`,
`retreat`, `avoid`. This console's token is not an OpenAI credential.

This mechanism can recover objectives and change learned preferences while
running. It cannot repair a defect in the native pathfinding implementation
or edit an authored route; those still need their normal code/data workflow.

Install and start the service after editing its user and paths:

```sh
sudo install -m 0644 deployment/brain/canary-brain.service /etc/systemd/system/canary-brain.service
sudo systemctl daemon-reload
sudo systemctl enable --now canary-brain
```

Start with both modes `shadow`, inspect proposed episodes, enable one pilot, then expand to three. Changing the server configuration requires the authorized operator command `/cavebot _global brain reload`. Restart the worker after changing its configuration. Do not use the unrelated general Lua `/reload scripts` operation for library deployment.

The operator-only `brain refresh_helpers` command refreshes the hardcoded bot helper file while preserving live Lua tables, strong Player references and runtime settings. It refuses to run during a bot reload. A normal native library reload snapshots registered bots, including those between Player instances, pauses population scheduling while materializing them and restores the previous scheduler state. Explicit `reload debug off` also repairs missing canonical registrations. A reported incomplete restoration requires operator investigation.

## Accounting and operations

The application cap is at most **USD 50 per calendar month in America/Sao_Paulo**. Integer nanodollars avoid rounding drift. Every billable attempt first reserves a conservative upper bound; successful responses settle returned input/cache/output usage. Reasoning is included in Responses output usage. Unknown charges retain reservations across restarts and month boundaries. There are no automatic SDK retries or model fallbacks. Provider faults back off for up to sixty seconds.

The cap covers this integration's ledger, not other applications using the same project/key. Configure an independent project limit in OpenAI if a project-wide limit is needed. Documented standard rates are encoded in `provider.py`; recheck them before changing model/pricing. Conservative retained reservations can require operator reconciliation against provider usage.

```sh
canary-brain status --state /var/lib/canary-brain/state.sqlite3
canary-brain inspect --state /var/lib/canary-brain/state.sqlite3
canary-brain checkpoint --state /var/lib/canary-brain/state.sqlite3 --name before-promotion
canary-brain rollback --state /var/lib/canary-brain/state.sqlite3 --name before-promotion
canary-brain forget --state /var/lib/canary-brain/state.sqlite3 --kind memory --key BOT_GUID:PLAYER_GUID
```

When `budget_file` differs, run `status` against it for financial/request telemetry and against `state_file` for gameplay/learning telemetry. `record-cost` seeds historical probe expenditure, with a unique ID, month and integer `--nanousd`; it refuses duplicate reservations.

Authorized in-game operator controls:

```text
/cavebot _global brain status
/cavebot _global brain disable
/cavebot "Bot Name" brain disable
/cavebot _global brain reload
```

Disable releases owned goals and hunt reservations while retaining native gameplay. Stop the worker for an immediate API-spending stop; native ownership expires within five seconds. To roll back the library, disable first, preserve a copy of the old library, replace by an atomic file rename and use the normal bot-engine hot reload. Never overwrite the bytes of a library that is currently memory-mapped. Docker mounts of individual files retain their inode: recreate that container to pick up an atomic replacement.

## Verification

The loader now requires matching ABI/preparation exports. Build the executable and
library together for this transition and deploy the matching Lua files. See the
[reload contract and remaining acceptance](../../tools/bot_brain/README.reload.md).

Run the commands from the repository root on Linux or WSL with Python 3.11+.
Use a Linux filesystem for the checkout and temporary test data. The source
metadata test needs Git, CMake 3.22+, Ninja, a C++20 compiler and nlohmann/json
headers. The standalone C++ check also needs GoogleTest. The reload smoke
accepts either Lua or LuaJIT.

```sh
python3 -m venv .venv
.venv/bin/pip install -r deployment/brain/requirements-dev.lock
.venv/bin/pip install -e 'deployment/brain[tracing]'
.venv/bin/mypy --config-file deployment/brain/pyproject.toml deployment/brain/src
.venv/bin/ruff check deployment/brain
(cd deployment/brain && ../../.venv/bin/python -m pytest)
g++ -std=c++20 -Isrc tests/unit/players/bot_brain_protocol_test.cpp -lgtest_main -lgtest -pthread -o /tmp/brain-protocol-test
/tmp/brain-protocol-test
lua tools/bot_brain/test_reload.lua
luajit tools/bot_brain/test_reload.lua
.venv/bin/python deployment/brain/tools/evaluate.py --output /tmp/brain-evaluation.json
```

`provider: "fake"` is an explicit offline fixture; it requires no key, issues no billable request and is never selected automatically. The Unix datagram integration test drives the real worker process with this fixture. Native unit tests also join the existing `canary_ut` target.

The legacy direct-OpenAI probe below requires a separate explicit paid opt-in
and does not send game actions. It does not qualify the LiteLLM M5 campaign;
use the [M5 wrapper](tools/M5_PILOT.md) for that path. Run it only where the
existing canonical ledger is mounted, without copying the database or creating
another monthly allowance. In WSL that authority is
`canary-bots-wsl_brain-state:/var/lib/canary-brain/state.sqlite3`.

```sh
CANONICAL_LEDGER=/var/lib/canary-brain/state.sqlite3
if test -f "$CANONICAL_LEDGER"; then
  .venv/bin/python deployment/brain/tools/probe.py --live \
    --credential /etc/canary-brain/openai.env \
    --state "$CANONICAL_LEDGER" \
    --output /var/lib/canary-brain/probe.json --samples 10 --max-effort --tool-result
else
  printf '%s\n' 'Existing canonical ledger is not mounted; probe was not started.' >&2
fi
```

See [EVALUATION.md](EVALUATION.md) for measured evidence, limitations and the human playtest rubric.

Official references: [Decisions guide](https://developers.openai.com/api/docs/guides/decisions), [Decisions API](https://developers.openai.com/api/reference/resources/decisions/methods/create), [function calling](https://developers.openai.com/api/docs/guides/function-calling), [GPT-6 Luna](https://developers.openai.com/api/docs/models/gpt-6-luna).


### Autonomous explorer

Set `autonomous_bot` in the **server** configuration to one GUID already in `bots`
(maximum three pilots total). Omit it or use `0` to retain party-only behavior.
This one bot stays awake, executes the same bounded hunt/shop adapters without a
party, and uses its persistent contextual policy even if the worker's global
`learning` gate is false. Other pilots retain that gate. This is experience-based
selection and memory, not online model-weight training.

Outside a party any real player can send `/brain <objective>` to the explorer.
Within a party the human leader controls goals; other players can converse and
suggest. Messages are bounded and rate limited. Newer authorized requests supersede
older unfinished responses. The native action catalog, level, stock, leases and
health checks constrain every proposal.

GPT-6 Luna Responses provides dialogue and a strategy hypothesis at most once per
ten minutes while idle; Decisions chooses from current safe actions. Verified
outcomes update the persistent policy; exploration and repetition penalties apply
to eligible hunts. The shared USD 50 monthly ledger covers both APIs and tests.
No available alternative means the bot may repeat the only suitable hunt; it never
unlocks an unsafe hunt just to create variety. Native healing/combat continues
without waiting for an API. Worker failure releases its goals to native AI.

The explorer leaves a native bot-only party when model ownership resumes, and
ordinary native recruitment excludes it while its model configuration is active.
Human parties retain normal invitation and leader authority. Idle explorers prefer
available work over an empty continuation; interrupted objectives can be retried
after reload without being mistaken for completed activities. When no hunt or
shop is available on the current floor, an idle explorer returns to town by the
normal planner; a healthy bot already near the temple cannot loop that return.
An ongoing return is allowed to finish without repeated automatic orders resetting
its planner. Navigation can still fail and must report that outcome. Native library
reactivation retains the engine's existing random home-city spawn behavior.

Native bots earn real experience and advance through the normal Player rules,
independently of whether the brain is enabled. Lifecycle checkpoints retain
progression through hibernation, reconnects and failed-save retries. Hunt learning
also counts confirmed monster deaths: an acquired
target is retained before the first attack so one-hit kills are observable.
Solo hunts evaluate a five-minute window; party hunts use fifteen minutes.
No confirmed combat progress is a failed hunt, rather than a positive reward for
walking. Stock increases are verified before rewarding a purchase. NPC approaches
use the actual live NPC's reachable interaction range, including shop counters.

Party hunt offerings require online members with at least 60% HP, within six tiles
on the same floor. The movement guard also runs before monster chasing; it pauses
the route while healing and existing attacks continue. Humans must still play
actively, especially through stairs. This does not guarantee an AFK player's survival.

### Optional Gemini Decision 2 classifier for explicit orders

An omitted `decision2` field keeps the existing route. With a normal LiteLLM Decisions
worker, set `decision2` to an object with `mode` (`shadow` or `active`) and
`configuration_sha256` (SHA-256 of the exact mounted Decisions proxy configuration).
The dedicated proxy needs the `canary-gemini-decision-2` alias from
[gateway.decisions.example.json](gateway/gateway.decisions.example.json), the same worker
credential and the [private one-use grant volume](gateway/README.md). Rebuild both
gateway policies and the worker together. The Google secret stays at the dedicated
proxy. Pricing is pinned at USD 0.10 per million input tokens, under the shared ledger.

Upgrade the worker before the game library. Only the native slash command sets
`channel=brain`. An old library sends `pm` and stays on the original route. To undo
the feature, remove the optional configuration. Restore the previous game before
restoring an older worker that cannot read this channel.

In shadow mode the original route makes the decision. A tracked background task
compares the suggestion against that proposal. Check the counts of agreement,
disagreement, deferral and provider failure in the worker log. Verify that shadow
preserves the control replies and actions in an isolated replay before enabling
active mode. The Google request contains the authorized command text (up to 300
characters) and fixed descriptions of available actions. The worker excludes
nearby chat, private messages, ordinary party messages, history, IDs and positions.
The text itself can contain personal information.

Active mode can propose only offered follow and hold actions. Plan and sequence
probabilities must each be at most 0.30, and actionability and choice confidence
at least 0.70. Other actions, uncertain answers and proxy failures defer to the
existing route. Budget denial stops the request. The controller and game retain
authority, freshness and eligibility checks. No autonomous or tactical decisions
use this classifier. Run `python -m pytest -q tests/test_decision2.py` in this directory.
