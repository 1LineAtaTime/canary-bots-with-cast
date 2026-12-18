# LiteLLM & Gemini Decisions Gateway (`deployment/brain/gateway`)

## Overview
Provides container images, Compose definitions, and route policy templates for running the LiteLLM proxy alongside Canary Brainâ€”including the standard UI/benchmark gateways and the dedicated Gemini Decision 1 and 2 gateway (`Dockerfile.decisions`, `gateway.decisions.example.json`).

## Interface
- `[Dockerfile.decisions]` / `[gateway.decisions.example.json]` â€” Non-root (`10001:10001`) LiteLLM `1.111.0rc1` proxy image and Decisions-mode config template routing alias `canary-gemini-decision-1` to `gemini/gemini-decision-1` and `canary-gemini-decision-2` to `gemini/gemini-decision-2` with `custom_auth: "gateway_policy.authenticate"`.
- `[Dockerfile]` / `[Dockerfile.benchmark]` / `[Dockerfile.ui]` / `[requirements.lock]` â€” Base, benchmark-isolated, and UI-enabled LiteLLM container builds with pinned Python dependencies.
- `[compose.yaml]` / `[compose.benchmark.yaml]` â€” Standalone and benchmark-isolated Docker Compose gateway stacks.
- `[gateway.example.yaml]` / `[gateway.named-credentials.example.json]` â€” Route templates for OpenAI/Gemini aliases (`canary-openai`, `canary-gemini`) and named UI credentials.

## Invariants
- The dedicated Decisions template disables retries, fallbacks, response caching, telemetry, and spend logs. The worker accounts for its paid attempts in the canonical SQLite ledger. See the [setup guide](../SETUP.pt-BR.md) for the UI gateway's usage reporting.
- `Dockerfile.decisions` runs as unprivileged user `10001:10001` with `CANARY_BENCHMARK_GATEWAY_ONLY=1`. The [WSL Compose service](../../wsl/compose.yaml) mounts the readable policy at `/app/gateway.yaml` as read-only.

## Side Effects
- Builds Docker images and serves HTTP inference endpoints on container port `4000`, forwarding authenticated requests to upstream OpenAI or Gemini APIs.

## Verification
- With the [development dependencies installed](../README.md#verification), run `cd deployment/brain` and `python -m pytest tests/test_gateway.py tests/test_gateway_setup.py` from the repository root.

## One-use worker reservations

The worker owns the canonical spending ledger. Only a successful reservation
may issue a 30-second grant. The gateway consumes its empty marker atomically
after checking the pinned configuration and exact request. Failed or uncertain
calls retain their liability under the existing settlement rules. Keep retries
disabled. Never distribute the grant volume to other clients or log the
reservation header. Only the worker and gateway processes are trusted here.
A compromised worker process or a writer to this volume is outside this boundary.

Rebuild worker and proxy images together before enabling traffic. WSL uses
a private temporary volume shared with the gateway services. Ensure that the
volume exists before launching a benchmark. Mount the same volume on any
isolated benchmark worker at /run/canary-grants and set CANARY_GRANT_DIR
to that path. For standalone Compose, create a dedicated runtime/gateway-grants
directory with write and search permissions limited to those processes.
Set the host worker's CANARY_GRANT_DIR to its absolute path. Use a local
filesystem supporting atomic unlink across all gateway instances. Missing
mounts, stale tickets and legacy bearer-only requests fail closed. Do not
mount the ledger or provider secrets into additional services. After stopping
all workers, remove stale empty markers before reusing persistent directories.
