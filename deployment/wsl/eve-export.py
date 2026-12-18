#!/usr/bin/env python3
"""Host-side, read-only Canary collector for Eve. Requires Python 3.11+.

Give --out a dedicated feed directory under a private parent (0700). Bind only
the feed (0755, files 0644) read-only into Eve. Every source publishes its own
{collected_at: Unix seconds, data: projection}. A failed source removes its
file and produces exit 1 without blocking the others or printing upstream text.
A RED digest is evidence. A successful lookup with no CI run gives ci: null.

Set CANARY_EVE_GH to override the host's gh executable. Private receipts next
to the feed limit each repository to one poll every 5 min (15 min for the
unauthenticated HTTPS fallback, even on failure). Cached files must match their
receipts. Cache hits never change collected_at. Readers must still enforce age
limits in case this process stops or the filesystem becomes unavailable.
"""

import argparse
import hashlib
import http.client
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
from pathlib import Path

HERE = Path(__file__).resolve().parent
GH = "/mnt/c/Program Files/GitHub CLI/gh.exe"
REPOS = {"canary": "dandpb/canary-bots-with-cast", "otclient": "dandpb/tibia-otclient"}
CLI_TTL, PUBLIC_TTL = 300, 900
MAX_BYTES = 8 * 1024 * 1024
MAX_INT = 2**53 - 1  # Eve consumes JSON numbers as JavaScript numbers.
ENDPOINTS = (
    "web",
    "supervision_panel",
    "litellm_liveliness",
    "game_status_port",
    "metrics_ui",
)
SERVICES = {
    "database",
    "game",
    "web",
    "brain",
    "monitor",
    "monitor-snapshot",
    "litellm",
    "litellm-db",
    "litellm-redis",
    "litellm-decisions",
    "clickhouse",
    "lens",
    "eve",
}
WARNING_PREFIXES = (
    "cannot list Compose services:",
    "game log scan failed:",
    "brain log scan failed:",
)
FINDINGS = {
    "brain worker pulse missing or stale",
    "progress pending after a recent confirmed save",
    "progress pending without a recent matching save",
    "live progress below persisted XP or level",
    "persisted XP matches the live observation",
    "the native census reports zero active bots",
    "the public status reports zero online characters and the active bot count is unknown",
    "no live Grizzle observation",
    "the live observation timestamp is unavailable or in the future",
    "persisted player progress is unavailable; durability is unverified",
    *(f"{name} is not reachable" for name in ENDPOINTS),
}
COUNT_FINDING = re.compile(
    r"the party cap refused [0-9]{1,12} group admissions since game start"
    r"|only [0-9]{1,12} (?:bots are active in the native census|players are online)"
    r"|the Grizzle observation is stale \([0-9]{1,12}s old\)"
)
REASONS = {
    "objective_timeout",
    "hunt_removed",
    "route_unavailable",
    "return_route_unavailable",
    "floor_route_unavailable",
    "shop_route_unavailable",
    "potion_shop_unavailable",
    "purchase_incomplete_or_insufficient_funds",
    "no_confirmed_combat_progress",
    "party_death",
    "death",
    "candidate_no_longer_eligible",
    "supplies_bought",
    "supplies_bought_and_party_rejoined",
    "worker_unavailable",
}

# Only workflow labels used by the reviewer cross the bind mount. Unknown jobs
# and steps still contribute their actual statuses, including failures.
JOBS = {
    "Canary quality",
    "Lua standalone (Lua 5.1 + LuaJIT)",
    "Python (brain + fixtures, ruff, mypy)",
    "C++ build + unit tests (Linux x64, GCC 13)",
    "OTClient quality",
    "Detect Build Scope",
    "Fast Checks",
    "Lua Syntax and Behavior",
    "Build - Linux / Compile (linux-debug)",
}
GROUPS = (
    "Fast Checks",
    "Lua Syntax and Behavior",
    "Build - Linux",
    "Build - Windows",
    "Build - macOS",
    "Build - Android APK",
    "Build - Docker",
    "Build - Browser",
)
STEPS = {
    "Require all test jobs for this revision",
    "Run standalone regression tests",
    "Brain test suite",
    "Offline release and camera tests",
    "Fixture test suite (offline)",
    "Verify market arithmetic and negative controls",
    "Unit, property, protocol and invariant checks",
    "Integration with disposable MariaDB",
    "Verify WSL migrations and recovery on a fresh MariaDB",
    "Verify jobs selected for this revision",
    "Checkout repository",
    "Validate required check decisions",
    "Compile scripts and verify spectator policy and Wheel points",
    "Run CTest",
}


def require(condition):
    if not condition:
        raise ValueError("invalid evidence")


def one_of(value, options):
    require(value in options)
    return value


def array(items):
    require(isinstance(items, list))
    return items


def number(value, minimum=0, fractional=False):
    require(type(value) is int or (fractional and type(value) is float))
    require(minimum <= value <= MAX_INT)
    return value


def integers(source, fields, minimum=0):
    return {
        field: number(source[field], minimum)
        for field in fields.split()
        if source.get(field) is not None
    }


def timestamp(value):
    require(
        re.fullmatch(
            r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}"
            r"(?:\.[0-9]{1,6})?(?:Z|[+-][0-9]{2}:[0-9]{2})",
            value,
        )
    )
    return datetime.fromisoformat(value).isoformat()


def check_time(at):
    require(-5 <= time.time() - at <= 90)


def service(item):
    name = item["service"]
    return {
        "service": name if name in SERVICES else "other",
        "state": one_of(
            item["state"],
            {
                "created",
                "dead",
                "exited",
                "paused",
                "removing",
                "restarting",
                "running",
                "unknown",
            },
        ),
        "health": one_of(item["health"], {"healthy", "none", "starting", "unhealthy"}),
        **integers(item, "restarts uptime_seconds"),
    }


def log_summary(scan, game):
    result = integers(scan, "error_lines")
    if scan.get("log_clock"):
        result["log_clock"] = integers(scan["log_clock"], "skew_seconds", -MAX_INT)
    if game and scan.get("save_health"):
        result["save_health"] = integers(scan["save_health"], "last_save_count")
    census = scan.get("census") if game else None
    if census and census["version"] == 2 and census["state"] == "available":
        counts = census["counts"]
        require(counts["version"] == 2 and counts["available"] is True)
        result["census"] = {
            "version": 2,
            "state": "available",
            "age_seconds": number(census["age_seconds"]),
            "sampled_at": timestamp(census["sampled_at"]),
            "counts": {
                "version": 2,
                "available": True,
                **integers(
                    counts,
                    "active humans awake hibernated registered materialized "
                    "watched_bots viewers anchors",
                ),
            },
        }
    return result


def project_digest(source):
    require(
        source["compose_project"] == "canary-bots-wsl"
        and source["window_seconds"] == 2700
    )
    require("deploy" not in source and not source.get("simulacao"))
    generated = timestamp(source["generated_at"])
    check_time(datetime.fromisoformat(generated).timestamp())
    require(type(source["lens_enabled"]) is bool)
    logs, endpoints = source["logs"], source["endpoints"]
    result = {
        "compose_project": "canary-bots-wsl",
        "window_seconds": 2700,
        "generated_at": generated,
        "verdict": one_of(source["verdict"], {"GREEN", "AMBER", "RED"}),
        "lens_enabled": source["lens_enabled"],
        "services": [service(s) for s in array(source["services"])],
        "logs": {
            name: log_summary(logs[name], name == "game")
            for name in ("game", "brain")
            if logs.get(name) is not None
        },
        "endpoints": {},
        # Preserve cardinality for the operator without forwarding free text.
        "warnings": [
            next((p for p in WARNING_PREFIXES if w.startswith(p)), "warning")
            for w in array(source["warnings"])
        ],
        "findings": [
            f if f in FINDINGS or COUNT_FINDING.fullmatch(f) else "finding"
            for f in array(source["findings"])
        ],
        "next_actions": ["action"] * len(array(source["next_actions"])),
    }
    for name in ENDPOINTS:
        if name in endpoints:
            reachable = endpoints[name]["reachable"]
            require(type(reachable) is bool)
            result["endpoints"][name] = {"reachable": reachable}
    if source.get("status"):
        result["status"] = integers(source["status"], "players_online")
    if source.get("grizzle_live"):
        live = source["grizzle_live"]
        require("id" not in live or live["id"] == 65001)
        result["grizzle_live"] = integers(live, "id xp level")
        if live.get("last_observation") is not None:
            result["grizzle_live"]["last_observation"] = number(
                live["last_observation"], fractional=True
            )
    if source.get("grizzle_persisted"):
        player = source["grizzle_persisted"]
        require(player["id"] == 65001)
        result["grizzle_persisted"] = integers(player, "id experience level")
    result.update(integers(source, "grizzle_age_seconds", -5))
    return result


def counters(row):
    # Brain stores counters as doubles. Never round fractional observations.
    result = {}
    for key, minimum in (("xp_delta", -MAX_INT), ("defeats_delta", 0)):
        if row.get(key) is not None:
            value = number(row[key], minimum, fractional=True)
            require(value == int(value))
            result[key] = int(value)
    return result


def project_episodes(source):
    track = source["data"]
    require(track["bot"] == "brain:65001" and not source.get("simulacao"))
    sampled = number(track["sampled_at"], fractional=True)
    check_time(sampled)
    episodes = track["episodes"]
    total, truncated = number(episodes["total"]), episodes["truncated"]
    rows = array(episodes["recent"])
    require(type(truncated) is bool and len(rows) == min(total, 40))
    recent = []
    for row in rows:
        started = number(row["started"], fractional=True)
        require(row["bot"] == 65001 and sampled - 86400 <= started <= sampled)
        reason = row.get("reason")
        item = {
            "bot": 65001,
            "started": started,
            "action": one_of(
                row["action"],
                {
                    "hunt",
                    "resupply",
                    "retreat",
                    "follow",
                    "target",
                    "hold",
                    "continue",
                    "other",
                },
            ),
            "status": one_of(
                row["status"],
                {
                    "completed",
                    "failed",
                    "rejected",
                    "cancelled",
                    "expired",
                    "proposed",
                    "accepted",
                    "running",
                },
            ),
            "reason": reason if reason in REASONS else None,
            **counters(row),
        }
        if "terminal" in row:
            require(type(row["terminal"]) is bool)
            item["terminal"] = row["terminal"]
        recent.append(item)
    return {
        "data": {
            "bot": "brain:65001",
            "sampled_at": sampled,
            "episodes": {"total": total, "truncated": truncated, "recent": recent},
        }
    }


def unique_keys(pairs):
    record = dict(pairs)
    require(len(record) == len(pairs))
    return record


def decode(payload):
    require(len(payload) <= MAX_BYTES)
    return json.loads(payload, object_pairs_hook=unique_keys)


def command(*args, timeout=8):
    output = subprocess.run(
        args,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        check=True,
        timeout=timeout,
        env={**os.environ, "GH_PROMPT_DISABLED": "1"},
    )
    return decode(output.stdout)


def get_json(connection, path):
    # http.client never follows redirects, reads .netrc or consults proxy variables.
    try:
        connection.request("GET", path, headers={"User-Agent": "canary-eve-export"})
        with connection.getresponse() as response:
            require(response.status == 200)
            return decode(response.read(MAX_BYTES + 1))
    finally:
        connection.close()


def digest(journal):
    return project_digest(
        command(
            sys.executable,
            "-B",
            str(HERE / "ops-digest.py"),
            "--window",
            "45m",
            "--json",
            "--status-journal",
            str(journal),
            timeout=45,
        )
    )


def episodes():
    return project_episodes(
        get_json(
            http.client.HTTPConnection("127.0.0.1", 8092, timeout=10),
            "/api/monitor/track?bot=brain%3A65001",
        )
    )


def gh_api(path):
    return command(
        os.environ.get("CANARY_EVE_GH", GH), "api", "--hostname", "github.com", path
    )


def public_api(path):
    return get_json(
        http.client.HTTPSConnection("api.github.com", timeout=8), "/" + path
    )


def outcome(item):
    return {
        "status": one_of(
            item["status"],
            {
                "completed",
                "in_progress",
                "queued",
                "pending",
                "requested",
                "waiting",
            },
        ),
        "conclusion": one_of(
            item["conclusion"],
            {
                None,
                "",
                "success",
                "failure",
                "cancelled",
                "skipped",
                "neutral",
                "stale",
                "timed_out",
                "action_required",
                "startup_failure",
            },
        ),
    }


def job_summary(job):
    name = job["name"]
    require(isinstance(name, str) and name)
    if name not in JOBS:
        name = next(
            (g for g in GROUPS if name == g or name.startswith(g + " / ")), "other"
        )
    result = {"name": name, **outcome(job)}
    if job.get("steps") is not None:
        result["steps"] = [
            {"name": s["name"] if s["name"] in STEPS else "other", **outcome(s)}
            for s in array(job["steps"])
        ]
    return result


def revision(repo, get):
    base = f"repos/{repo}"
    ref = get(f"{base}/git/ref/heads/main")
    require(ref["ref"] == "refs/heads/main" and ref["object"]["type"] == "commit")
    sha = ref["object"]["sha"]
    require(re.fullmatch("[0-9a-f]{40}", sha))
    listing = get(
        f"{base}/actions/workflows/ci.yml/runs"
        f"?branch=main&event=push&head_sha={sha}&per_page=1"
    )
    runs = array(listing["workflow_runs"])
    require(len(runs) == min(number(listing["total_count"]), 1))
    if not runs:
        return {"revision": sha, "ci": None}

    run = runs[0]
    run_id = number(run["id"], 1)
    url = f"https://github.com/{repo}/actions/runs/{run_id}"
    require(
        run["name"] == "CI"
        and run["html_url"] == url
        and run["head_sha"] == sha
        and run["head_branch"] == "main"
        and run["event"] == "push"
    )
    page = get(f"{base}/actions/runs/{run_id}/jobs?per_page=100")
    jobs = array(page["jobs"])
    require(len(jobs) == number(page["total_count"]))
    require(all(j["run_id"] == run_id and j["head_sha"] == sha for j in jobs))
    return {
        "revision": sha,
        "ci": {
            "headSha": sha,
            "workflowName": "CI",
            "url": url,
            "updatedAt": timestamp(run["updated_at"]),
            **outcome(run),
            "jobs": [job_summary(j) for j in jobs],
        },
    }


def write_json(path, data, mode):
    payload = json.dumps(data, allow_nan=False, separators=(",", ":")).encode() + b"\n"
    require(len(payload) <= MAX_BYTES)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as temp:
        temporary = Path(temp.name)
        try:
            temp.write(payload)
            temp.close()
            temporary.chmod(mode)
            temporary.replace(path)
        finally:
            temporary.unlink(missing_ok=True)
    return hashlib.sha256(payload).hexdigest()


def publish(path, at, data):
    return write_json(path, {"collected_at": at, "data": data}, 0o644)


def current_receipt(receipt, at):
    if not receipt.exists():
        return None
    try:
        previous = decode(receipt.read_bytes())
        age = at - number(previous["at"])
        ttl = one_of(previous["ttl"], {CLI_TTL, PUBLIC_TTL})
        return previous if 0 <= age < ttl else None
    except (ValueError, KeyError, TypeError):
        # A corrupt receipt cannot certify the feed. Replace it on a fresh poll.
        return None


def refresh_ci(path, at):
    name = path.stem
    receipt = path.parent.parent / f".{path.parent.name}-{name}.json"
    previous = current_receipt(receipt, at)
    if previous is not None:
        require(previous["hash"] and path.is_file() and not path.is_symlink())
        require(path.stat().st_size <= MAX_BYTES)
        require(previous["hash"] == hashlib.sha256(path.read_bytes()).hexdigest())
        return

    # Reserve the interval before polling. A failed or interrupted poll must
    # neither consume the public quota every minute nor renew old evidence.
    poll = {"at": at, "ttl": CLI_TTL, "hash": None}
    write_json(receipt, poll, 0o600)
    try:
        result = revision(REPOS[name], gh_api)
    except (OSError, subprocess.SubprocessError):
        print(f"{name}: gh unavailable, trying public API", file=sys.stderr)
        poll["ttl"] = PUBLIC_TTL
        write_json(receipt, poll, 0o600)
        result = revision(REPOS[name], public_api)
    poll["hash"] = publish(path, at, result)
    write_json(receipt, poll, 0o600)


def refresh(out, name):
    path = out / f"{name}.json"
    try:
        at = int(time.time())
        if name in REPOS:
            refresh_ci(path, at)
        else:
            data = (
                digest(out.parent / "status.jsonl") if name == "digest" else episodes()
            )
            publish(path, at, data)
        return True
    except Exception:  # noqa: BLE001 - isolate each source at the publication boundary
        # Do not include URLs, exception strings, command output or raw logs.
        try:
            path.unlink(missing_ok=True)
        except OSError:
            print(f"{name}: cannot remove previous file", file=sys.stderr)
        print(f"{name}: unavailable", file=sys.stderr)
        return False


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    out = parser.parse_args(argv).out.absolute()
    try:
        out.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        require(not out.is_symlink() and not out.parent.is_symlink())
        if os.name == "posix":
            require(out.parent.stat().st_mode & 0o077 == 0)
        out.mkdir(mode=0o755, exist_ok=True)
        out.chmod(0o755)  # The bind-mounted directory must support a different UID.
    except (OSError, ValueError):
        print(
            "feed unavailable: use a dedicated directory under a private parent",
            file=sys.stderr,
        )
        return 2
    # Bound latency per source independently. The timer never overlaps its unit.
    with ThreadPoolExecutor(max_workers=4) as pool:
        results = list(
            pool.map(lambda name: refresh(out, name), ("digest", "episodes", *REPOS))
        )
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
