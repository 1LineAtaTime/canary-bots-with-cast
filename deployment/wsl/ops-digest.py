#!/usr/bin/env python3
"""Read-only daily ops digest for the canary-bots-wsl Compose deployment.

Collects the following evidence without changing running services:

* service health for every container in the ``canary-bots-wsl`` Compose project;
* the native status protocol answer (uptime, protocol version, online players);
* the live Grizzle (bot 65001) state from the brain worker status record;
* the persisted Grizzle row from the game database, to prove XP and level are
  not being lost between saves;
* the last player-save outcome, because a failing save silently drops progress;
* recent error and warning signatures from the game and brain logs;
* reachability of the LiteLLM gateway, the supervision panel and the metrics UI.

Every read is a ``docker inspect`` / ``docker exec`` / HTTP GET / TCP request.
This tool never writes to the database, never inserts a bot command, never
restarts a container and never touches a volume. The scheduled Eve collector
opts into a local WSL status journal separately from the default read-only run.

Run it from Windows or from WSL; it talks to Docker either way:

    python deployment/wsl/ops-digest.py
    python deployment/wsl/ops-digest.py --json
    python deployment/wsl/ops-digest.py --window 60m --out digest.md
"""

import argparse
import json
import os
import re
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
import xml.etree.ElementTree as ET
from datetime import UTC, datetime, timedelta
from pathlib import Path

# The operational checkout includes the monitor's standard-library parser.
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "brain/src"))
from canary_brain.population_census import COUNTERS, MAX_AGE, choose_census

PROJECT = "canary-bots-wsl"
GRIZZLE_ID = 65001
# Serial save queue cooldown is 30s. Allow 15s for scheduling and collection.
RECENT_SAVE_SECONDS = 45
SAVE_RECEIPT = re.compile(
    rf"\[[0-9-]{{10}} [0-9:.]{{12}}\] \[info\] \[ProgressSave\] guid={GRIZZLE_ID} "
    r"level=([0-9]{1,10}) xp=([0-9]{1,20}) *"
)
STATUS_PORT = 7173
DEFAULT_HISTORY = (
    "/home/daniel/canary-bots-wsl/deployment/wsl/runtime/monitor-grizzle.jsonl"
)
MIN_PLAYERS_ONLINE = 10
LENS_SERVICES = {"lens", "clickhouse"}

# Canary 15.25 uses year-month-day; older images logged year-day-month.
APP_TIME_PATTERN = re.compile(r"\[(\d{4}-\d{2}-\d{2})[ T](\d{2}:\d{2}:\d{2})")
DOCKER_TIME_PATTERN = re.compile(r"^(\d{4}-\d{2}-\d{2}T[0-9:.]+Z)\s")

# Canary logs look like "[2026-06-11 22:34:03.843] [info] ...". Match on the
# level marker, not on words such as "failed" that also appear inside metrics
# of healthy info lines (for example "failed=0").
ERROR_PATTERN = re.compile(r"\[(error|fatal|critical|panic)\]", re.IGNORECASE)
WARNING_PATTERN = re.compile(r"\[(warning|warn)\]", re.IGNORECASE)
TRACEBACK_PATTERN = re.compile(
    r"Traceback \(most recent call last\)|^\s*\w*(Error|Exception):|"
    r"std::terminate|Assertion .*failed|SIGSEGV|SIGABRT",
    re.IGNORECASE,
)
NOISE_PATTERN = re.compile(r"(0x[0-9a-f]+|\b\d{3,}\b|[0-9a-f]{8,})", re.IGNORECASE)
SAVE_PATTERN = re.compile(r"Saving (\d+) players", re.IGNORECASE)
SAVED_PATTERN = re.compile(r"Players saved in ([\d.]+) milliseconds", re.IGNORECASE)
CAPTURE_PATTERN = re.compile(
    r"Captured (\d+) players for server save(?: in [\d.]+ milliseconds)?",
    re.IGNORECASE,
)
COMPLETED_SAVE_PATTERN = re.compile(
    r"Server saved (\d+) players in (\d+(?:\.\d+)?) milliseconds",
    re.IGNORECASE,
)

ACTIVITY_PATTERN = re.compile(r"\[(PTRAIL|MARKET_PASS|BotSupport)\]", re.IGNORECASE)
PAIR_PATTERN = re.compile(r"([A-Za-z][A-Za-z0-9_]*)=('[^']*'|\"[^\"]*\"|\S+)")

WORKER_READ = r"""
import json, sqlite3
db = sqlite3.connect('file:/var/lib/canary-brain/state.sqlite3?mode=ro', uri=True)
row = db.execute("SELECT data FROM records WHERE kind='status' AND key='65001'").fetchone()
item = json.loads(row[0]) if row else {}
keys = ('position', 'objective', 'state', 'health', 'potions', 'xp', 'level',
        'objective_defeats', 'last_observation', 'eligible', 'kills', 'target',
        'waypoint', 'script')
print(json.dumps({k: item.get(k) for k in keys if k in item}))
"""

PLAYER_QUERY = (
    "SELECT id, name, level, experience, health, healthmax, posx, posy, posz, "
    "lastlogin, UNIX_TIMESTAMP() FROM players WHERE id={pid};"
)


def run(args, timeout=25, stdin=None):
    """Run a command and return (stdout, stderr, returncode) without raising."""
    try:
        proc = subprocess.run(
            args,
            check=False,
            input=stdin,
            text=True,
            capture_output=True,
            timeout=timeout,
        )
    except subprocess.TimeoutExpired:
        return "", f"timeout after {timeout}s", 124
    except FileNotFoundError as exc:
        return "", str(exc), 127
    return proc.stdout, proc.stderr, proc.returncode


def db_query(sql):
    """Run a read-only SQL statement through the MariaDB container.

    The statement is passed as a positional argument so it is never
    interpolated into the shell command string.
    """
    args = [
        "docker",
        "exec",
        "-i",
        f"{PROJECT}-database-1",
        "sh",
        "-c",
        'MYSQL_PWD="$MARIADB_PASSWORD" mariadb -u canary canary -N -B -e "$1"',
        "sh",
        sql,
    ]
    out, err, code = run(args)
    if code != 0:
        return None, err.strip() or f"exit {code}"
    rows = [line.split("\t") for line in out.strip().splitlines() if line.strip()]
    return rows, None


def compose_containers():
    """Map Compose service name -> container name for the deployment."""
    fmt = '{{.Names}}\t{{.Label "com.docker.compose.service"}}\t{{.State}}\t{{.Status}}'
    fmt += '\t{{.Label "canary.qa.pilot"}}\t{{.Label "canary.qa.role"}}'
    out, err, code = run(
        [
            "docker",
            "ps",
            "-a",
            "--filter",
            f"label=com.docker.compose.project={PROJECT}",
            "--format",
            fmt,
        ]
    )
    if code != 0:
        return {}, err.strip()
    containers = {}
    for line in out.splitlines():
        parts = line.split("\t")
        if len(parts) < 2:
            continue
        # release_pilot shares the Compose project. Never suppress an entry by name alone.
        if len(parts) == 6:
            token, role = parts[4:]
            if (
                re.fullmatch(r"[0-9a-f]{16}", token)
                and role in {"database", "game", "web", "brain", "monitor-snapshot", "monitor"}
                and parts[0] == parts[1] == f"tibia-qa-{token}-{role}"
            ):
                continue
        containers[parts[1]] = {
            "container": parts[0],
            "state": parts[2] if len(parts) > 2 else "unknown",
            "status": parts[3] if len(parts) > 3 else "unknown",
        }
    return containers, None


def service_details(containers):
    """Enrich each service with health, uptime and restart count."""
    services = []
    for service, info in sorted(containers.items()):
        out, _, code = run(["docker", "inspect", info["container"]], timeout=20)
        detail = {
            "service": service,
            "container": info["container"],
            "state": info["state"],
            "status": info["status"],
            "health": "none",
            "restarts": None,
            "started_at": None,
            "exit_code": None,
            "uptime_seconds": None,
        }
        if code == 0 and out.strip():
            try:
                meta = json.loads(out)[0]
            except (json.JSONDecodeError, IndexError):
                meta = {}
            state = meta.get("State", {})
            detail["state"] = state.get("Status", detail["state"])
            detail["health"] = (state.get("Health") or {}).get("Status", "none")
            detail["restarts"] = meta.get("RestartCount")
            detail["started_at"] = state.get("StartedAt")
            detail["exit_code"] = state.get("ExitCode")
            detail["uptime_seconds"] = started_ago(state.get("StartedAt"))
        services.append(detail)
    return services


def started_ago(started_at):
    """Seconds since an RFC3339 timestamp, or None when unparsable."""
    if not started_at or started_at.startswith("0001"):
        return None
    try:
        stamp = datetime.fromisoformat(started_at)
    except ValueError:
        return None
    return int((datetime.now(UTC) - stamp).total_seconds())


def native_status(host="127.0.0.1", port=STATUS_PORT, timeout=10):
    """One bounded TSQP attempt. Error codes never include server payloads."""
    data = bytearray()
    deadline = time.monotonic() + timeout
    limit = 256 * 1024
    try:
        with socket.create_connection((host, port), timeout=timeout) as connection:
            connection.settimeout(min(timeout, 3))
            connection.sendall(b"\x06\x00\xff\xffinfo")
            while b"</tsqp>" not in data:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError
                connection.settimeout(min(3, remaining))
                chunk = connection.recv(min(65536, limit + 1 - len(data)))
                if not chunk:
                    return None, "truncated" if data else "empty"
                data.extend(chunk)
                if len(data) > limit:
                    return None, "oversize"
    except TimeoutError:
        return None, "timeout"
    except OSError:
        return None, "socket"
    try:
        if b"<!DOCTYPE" in data or b"<!ENTITY" in data:
            return None, "invalid_xml"
        root = ET.fromstring(data)
        server, players, monsters = (
            root.find("serverinfo"),
            root.find("players"),
            root.find("monsters"),
        )
        if root.tag != "tsqp" or server is None or server.get("client") != "15.25":
            return None, "unexpected_protocol"
        online = players.get("online", "") if players is not None else ""
        if not online.isascii() or not online.isdecimal() or len(online) > 10:
            return None, "invalid_online"
        for element, field in (
            (server, "uptime"),
            (players, "max"),
            (players, "peak"),
            (monsters, "total"),
        ):
            value = element.get(field) if element is not None else None
            if value is not None and (
                not value.isascii() or not value.isdecimal() or len(value) > 20
            ):
                return None, "invalid_counter"
        return {
            "uptime_seconds": int(server.get("uptime", 0)),
            "client_protocol": server.get("client"),
            "server_version": server.get("version"),
            "server_name": server.get("servername"),
            "players_online": int(online),
            "players_max": int(players.get("max", 0)),
            "players_peak": int(players.get("peak", 0)),
            "monsters": int(monsters.get("total", 0)) if monsters is not None else None,
        }, None
    except (ET.ParseError, LookupError, ValueError):
        return None, "invalid_xml"


STATUS_JOURNAL_LIMIT = 4 * 1024 * 1024
STATUS_INTERVAL = 6  # The WSL game sets statusTimeout to 5 seconds.
STATUS_GAP = 60  # Two periods of the Eve timer.


def append_sample(path, row):
    """Only the scheduled exporter opts in. Keep two private segments."""
    payload = (json.dumps(row, separators=(",", ":")) + "\n").encode()
    if path.exists() and path.stat().st_size + len(payload) > STATUS_JOURNAL_LIMIT:
        path.replace(path.with_name(path.name + ".1"))
    flags = os.O_CREAT | os.O_NOFOLLOW | os.O_APPEND | os.O_WRONLY
    with os.fdopen(os.open(path, flags, 0o600), "ab") as stream:
        stream.write(payload)
        stream.flush()
        os.fsync(stream.fileno())


def recover_sample(journal, previous, port):
    """A killed collector may leave a reservation but no terminal record."""
    if journal.exists():
        with journal.open("rb") as stream:
            stream.seek(max(0, os.fstat(stream.fileno()).st_size - 1024))
            rows = stream.read().splitlines()
        if rows:
            try:
                if json.loads(rows[-1]).get("at") == previous:
                    return  # The process stopped between fsync and marking completion.
            except (ValueError, AttributeError):
                # Preserve a torn final write for inspection and resume on a clean segment.
                journal.replace(journal.with_name(journal.name + ".1"))
    append_sample(
        journal,
        {
            "at": previous,
            "port": port,
            "duration_ms": None,
            "outcome": "no_measurement",
            "reason": "interrupted",
        },
    )


def sample_status(port, journal):
    """Serialize scheduled polls on WSL, including concurrent manual timer runs."""
    if journal is None:
        return native_status(port=port)
    import fcntl

    lock_path = journal.with_name(journal.name + ".lock")
    flags = os.O_CREAT | os.O_NOFOLLOW | os.O_RDWR
    with os.fdopen(os.open(lock_path, flags, 0o600), "r+") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        reservation = lock.read()
        now = datetime.now(UTC)
        tick = time.monotonic()
        row = {"at": now.isoformat(), "port": port}
        corrupt = False
        if reservation:
            try:
                previous, previous_tick = reservation.split()
                elapsed = (now - datetime.fromisoformat(previous)).total_seconds()
                # Linux monotonic time is shared by processes and resists clock steps.
                # It may reset on reboot, so fall back to wall time in that case.
                since = tick - float(previous_tick)
            except (TypeError, ValueError):
                corrupt = True
            else:
                if not reservation.endswith("\n"):
                    recover_sample(journal, previous, port)
                    lock.write("\n")
                    lock.flush()
                if 0 <= (since if since >= 0 else elapsed) < STATUS_INTERVAL:
                    append_sample(
                        journal,
                        {
                            **row,
                            "duration_ms": None,
                            "outcome": "no_measurement",
                            "reason": "interval",
                        },
                    )
                    return None, "interval"
                if elapsed > STATUS_GAP or elapsed < 0:
                    row["gap_seconds"] = round(elapsed, 3)

        # Reserve before I/O so even an interrupted poll cannot cause a burst.
        # A trailing newline marks completion only after the journal is durable.
        lock.seek(0)
        lock.write(f"{row['at']} {tick}")
        lock.truncate()
        lock.flush()
        os.fsync(lock.fileno())
        if corrupt:
            append_sample(
                journal,
                {
                    **row,
                    "duration_ms": None,
                    "outcome": "no_measurement",
                    "reason": "damaged_reservation",
                },
            )
            lock.write("\n")
            return None, "interval"
        started = time.monotonic()
        status, error = native_status(port=port)
        row["duration_ms"] = round(1000 * (time.monotonic() - started), 3)
        if status is not None:
            row.update(outcome="valid", online=status["players_online"])
        elif error in ("timeout", "socket"):
            row.update(outcome="unavailable", reason=error)
        else:
            row.update(outcome="invalid", reason=error)
        append_sample(journal, row)
        lock.write("\n")
        return status, error


def http_probe(url, timeout=8):
    try:
        with urllib.request.urlopen(url, timeout=timeout) as response:
            body = response.read(2048)
            return {
                "url": url,
                "reachable": True,
                "status": response.status,
                "bytes": len(body),
            }
    except urllib.error.HTTPError as exc:
        return {
            "url": url,
            "reachable": True,
            "status": exc.code,
            "bytes": 0,
            "note": "reachable but not authorized",
        }
    except Exception as exc:  # noqa: BLE001 - the probe reports, never raises
        return {
            "url": url,
            "reachable": False,
            "status": None,
            "note": type(exc).__name__,
        }


def tcp_probe(host, port, timeout=6):
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def worker_status(containers):
    """Read the live Grizzle record from the brain worker (read-only SQLite)."""
    brain = containers.get("brain")
    if not brain:
        return None, "brain service is not part of the deployment"
    out, err, code = run(
        ["docker", "exec", brain["container"], "python", "-c", WORKER_READ], timeout=20
    )
    if code != 0:
        return None, err.strip() or f"exit {code}"
    try:
        return json.loads(out.strip() or "{}"), None
    except json.JSONDecodeError as exc:
        return None, f"unreadable worker record: {exc}"


def persisted_player():
    """Read the persisted Grizzle row straight from the game database."""
    rows, error = db_query(PLAYER_QUERY.format(pid=GRIZZLE_ID))
    if error:
        return None, error
    if not rows:
        return None, f"no player row for id {GRIZZLE_ID}"
    row = rows[0]
    names = [
        "id",
        "name",
        "level",
        "experience",
        "health",
        "healthmax",
        "posx",
        "posy",
        "posz",
        "lastlogin",
        "now",
    ]
    values = dict(zip(names, row))
    try:
        return {
            "id": int(values["id"]),
            "name": values["name"],
            "level": int(values["level"]),
            "experience": int(values["experience"]),
            "health": int(values["health"]),
            "healthmax": int(values["healthmax"]),
            "position": [int(values["posx"]), int(values["posy"]), int(values["posz"])],
            "lastlogin": int(values["lastlogin"]),
            "lastlogin_age_seconds": int(values["now"]) - int(values["lastlogin"]),
        }, None
    except (KeyError, ValueError) as exc:
        return None, f"unexpected player row: {exc}"


def parse_duration(text):
    """Turn "30m" / "2h" / "600" / "1d" into a number of seconds."""
    match = re.fullmatch(r"\s*(\d+)\s*([smhd])?\s*", str(text), re.IGNORECASE)
    if not match:
        raise ValueError(f"cannot parse duration: {text!r}")
    amount = int(match.group(1))
    unit = (match.group(2) or "s").lower()
    return amount * {"s": 1, "m": 60, "h": 3600, "d": 86400}[unit]


def app_time(line, reference=None):
    """Parse a Canary timestamp using Docker UTC to resolve the date format."""
    match = APP_TIME_PATTERN.search(line)
    if not match:
        return None

    value = f"{match.group(1)} {match.group(2)}"
    formats = ["%Y-%d-%m %H:%M:%S"]
    if reference is not None:
        formats.append("%Y-%m-%d %H:%M:%S")

    candidates = []
    for date_format in formats:
        try:
            candidates.append(datetime.strptime(value, date_format))
        except ValueError:
            continue

    if not candidates:
        return None
    if reference is None:
        return candidates[0]
    return min(candidates, key=lambda stamp: abs(stamp - reference))


def log_time(line):
    docker_time = None
    match = DOCKER_TIME_PATTERN.match(line)
    if match:
        try:
            docker_time = (
                datetime.fromisoformat(match.group(1))
                .astimezone(UTC)
                .replace(tzinfo=None)
            )
        except ValueError:
            pass
    return app_time(line, docker_time) or docker_time


def log_error(line):
    payload = DOCKER_TIME_PATTERN.sub("", line, count=1)
    return bool(
        ERROR_PATTERN.search(payload)
        or TRACEBACK_PATTERN.search(payload)
        or payload.startswith("Companion service stopped:")
    )


def read_census(lines, now):
    """Compare sample ages on the Docker UTC clock even across image rollbacks."""
    samples = []
    for line in lines:
        if "[BotPopulation]" not in line and "[BotHibernation]" not in line:
            continue
        match = DOCKER_TIME_PATTERN.match(line)
        if match:
            try:
                samples.append((datetime.fromisoformat(match[1]).timestamp(), line))
            except ValueError:
                continue
    chosen = choose_census(samples, now)
    if chosen is None:
        return None
    stamp, counts, _ = chosen
    age = max(0, now - stamp)
    state = "available" if counts["available"] else "unavailable"
    if age > MAX_AGE:
        state = "stale"
    return {
        "version": counts["version"],
        "sampled_at": datetime.fromtimestamp(stamp, UTC).isoformat(),
        "age_seconds": int(age),
        "state": state,
        "counts": counts if state == "available" else {},
    }


def latest_progress(lines):
    """Only a full commit from this game can corroborate the database row."""
    for line in reversed(lines):
        stamp = DOCKER_TIME_PATTERN.match(line)
        if stamp and (match := SAVE_RECEIPT.fullmatch(line[stamp.end() :])):
            try:
                saved_at = datetime.fromisoformat(stamp[1]).timestamp()
            except (ValueError, OverflowError):
                return None
            return {"at": saved_at, "level": int(match[1]), "xp": int(match[2])}
    return None


def current_sample(report, service, at, max_age):
    # A stop/start of the same container preserves its previous Docker log.
    started = next(
        (s.get("started_at") for s in report["services"] if s["service"] == service),
        None,
    )
    if not started or at is None:
        return False
    try:
        stamp = datetime.fromisoformat(started)
    except (TypeError, ValueError):
        return False
    return (
        stamp.tzinfo is not None
        and stamp.year > 1
        and stamp.timestamp() <= at
        and 0 <= time.time() - at <= max_age
    )


def recent_commit(report, persisted):
    scan = (report.get("logs") or {}).get("game") or {}
    receipt = scan.get("grizzle_commit")
    return (
        receipt is not None
        and persisted.get("id") == GRIZZLE_ID
        and report["grizzle_live"].get("id", GRIZZLE_ID) == GRIZZLE_ID
        and "grizzle_age_seconds" in report
        and current_sample(report, "game", receipt["at"], RECENT_SAVE_SECONDS)
        and receipt["at"]
        <= float(report["grizzle_live"]["last_observation"])
        <= time.time()
        and receipt["level"] == persisted["level"]
        and receipt["xp"] == persisted["experience"]
    )


def scan_logs(containers, service, window_seconds):
    """Cluster recent error lines into signatures and read save health.

    The window is applied to the application's own timestamps. `docker logs
    --timestamps --tail` provides a bounded log and the UTC reference for
    interpreting both Canary date formats.
    """
    info = containers.get(service)
    if not info:
        return None, f"{service} service is not part of the deployment"
    # Docker's local driver can return success and no lines for an oversized
    # tail after a restart. Retry only empty reads. Never merge overlapping logs.
    for limit in ("5000", "1500", "300"):
        out, err, code = run(
            ["docker", "logs", "--timestamps", "--tail", limit, info["container"]],
            timeout=45,
        )
        if code != 0:
            return None, err.strip() or f"exit {code}"
        combined = out + "\n" + err
        if combined.strip():
            break
    else:
        return None, f"{service} log tail returned no evidence"

    lines = [line for line in combined.splitlines() if line]
    stamps = [stamp for stamp in (log_time(line) for line in lines) if stamp]
    newest = max(stamps) if stamps else None
    oldest = min(stamps) if stamps else None
    cutoff = (newest - timedelta(seconds=window_seconds)) if newest else None
    if lines and newest is None:
        return (
            None,
            f"{service} log tail has no parseable timestamp; error assessment unavailable",
        )

    selected = []
    unparsed = 0
    for line in lines:
        stamp = log_time(line)
        if stamp is None:
            unparsed += 1
            if log_error(line):
                return (
                    None,
                    f"{service} log contains an error without a timestamp; window unavailable",
                )
            continue
        if cutoff is None or stamp >= cutoff:
            selected.append(line)

    signatures = {}
    errors = 0
    warnings = 0
    for line in selected:
        is_error = log_error(line)
        if is_error:
            errors += 1
        elif WARNING_PATTERN.search(line):
            warnings += 1
        else:
            continue
        signature = NOISE_PATTERN.sub("#", line.strip())[:180]
        signatures[signature] = signatures.get(signature, 0) + 1
    ranked = sorted(signatures.items(), key=lambda kv: kv[1], reverse=True)[:5]
    result = {
        "service": service,
        "window_seconds": window_seconds,
        "lines_in_window": len(selected),
        "lines_without_timestamp": unparsed,
        "error_lines": errors,
        "warning_lines": warnings,
        "top_signatures": [{"count": count, "signature": sig} for sig, count in ranked],
    }
    if newest:
        skew = (datetime.now(UTC).replace(tzinfo=None) - newest).total_seconds()
        result["log_clock"] = {
            "newest_entry": newest.isoformat(),
            "oldest_entry": oldest.isoformat() if oldest else None,
            "skew_seconds": int(skew),
        }
    if service == "brain":
        # Other output can continue even if the worker loop stalls.
        pulse = next(
            (
                log_time(line)
                for line in reversed(lines)
                if DOCKER_TIME_PATTERN.match(line)
                and DOCKER_TIME_PATTERN.sub("", line, count=1)
                == "Brain worker loop active"
            ),
            None,
        )
        result["pulse_at"] = pulse.replace(tzinfo=UTC).timestamp() if pulse else None
    if service == "game":
        result["grizzle_commit"] = latest_progress(selected)
        result["save_health"] = completed_save_health(selected)
        census = read_census(lines, time.time())
        result["census"] = census
        if census and census["counts"].get("active") is not None:
            # Preserve the historical JSON keys when a global count is available.
            counts = census["counts"]
            result["save_health"].update(
                tracked_bots=counts["active"],
                awake=counts["awake"],
                hibernated=counts["hibernated"],
            )
        activity = {}
        for tag in ("PTRAIL", "MARKET_PASS", "BotSupport"):
            for line in reversed(selected):
                if f"[{tag}]" not in line:
                    continue
                activity = {
                    key: value.strip("'\"")
                    for key, value in PAIR_PATTERN.findall(line)
                    if key != "source_name"
                }
                activity["_source"] = tag
                break
            if activity:
                break
        if activity:
            result["activity"] = activity
    return result, None


def completed_save_health(lines):
    """Count/duration come from completion; capture alone is not a saved batch."""
    count = duration = pending_count = captured_count = None
    for line in lines:
        capture = CAPTURE_PATTERN.search(line) or SAVE_PATTERN.search(line)
        if capture:
            pending_count = captured_count = int(capture.group(1))
        completed = COMPLETED_SAVE_PATTERN.search(line)
        legacy = SAVED_PATTERN.search(line)
        if completed:
            count = int(completed.group(1))
            duration = float(completed.group(2))
            pending_count = None
        elif legacy:
            # Older completion messages did not include their count. Only pair
            # with a preceding capture in this window, never a later capture.
            count = pending_count
            duration = float(legacy.group(1))
            pending_count = None
    return {
        "last_save_count": count,
        "last_save_milliseconds": duration,
        "last_capture_count": captured_count,
    }


def read_history(path, limit=200):
    """Read the monitor history, from the local path or from WSL."""
    content = None
    try:
        with open(path, "r", encoding="utf-8") as handle:
            content = handle.read()
    except OSError:
        out, _, code = run(["wsl", "-d", "Ubuntu", "--", "cat", path], timeout=20)
        if code == 0:
            content = out
    if not content:
        return []
    rows = []
    for line in content.splitlines()[-limit:]:
        try:
            rows.append(json.loads(line))
        except json.JSONDecodeError:
            continue
    return rows


def latest_history_state(rows):
    """Most recent history row that carries XP/level."""
    for row in reversed(rows):
        if row.get("xp") is not None:
            return row
    return None


def lens_enabled(services):
    return any(
        service["service"] in LENS_SERVICES
        and service["state"] not in {"created", "exited"}
        for service in services
    )


def build_digest(args):
    report = {
        "generated_at": datetime.now(UTC).isoformat(),
        "compose_project": PROJECT,
        "window_seconds": args.window_seconds,
        "warnings": [],
    }
    # Record status before Docker or HTTP reads can block the collector.
    status, error = sample_status(
        args.status_port, getattr(args, "status_journal", None)
    )
    report["status"] = status
    if error:
        report["status_error"] = error
        report["warnings"].append(f"native status unavailable: {error}")

    containers, error = compose_containers()
    if error:
        report["warnings"].append(f"cannot list Compose services: {error}")
    report["services"] = service_details(containers)

    live, error = worker_status(containers)
    if error:
        report["warnings"].append(f"brain worker unreadable: {error}")
    report["grizzle_live"] = live

    persisted, error = persisted_player()
    if error:
        report["warnings"].append(f"persisted player row unreadable: {error}")
    report["grizzle_persisted"] = persisted

    history = read_history(args.history)
    previous = latest_history_state(history)
    report["history"] = {
        "path": args.history,
        "entries": len(history),
        "last_recorded": previous,
    }

    report["logs"] = {}
    for service in ("game", "brain"):
        scan, error = scan_logs(containers, service, args.window_seconds)
        if error:
            report["warnings"].append(f"{service} log scan failed: {error}")
        report["logs"][service] = scan

    report["endpoints"] = {
        "litellm_liveliness": http_probe("http://127.0.0.1:4000/health/liveliness"),
        "supervision_panel": http_probe("http://127.0.0.1:8091/"),
        "web": http_probe("http://127.0.0.1:8080/"),
        "game_status_port": {
            "url": f"tcp://127.0.0.1:{args.status_port}",
            "reachable": tcp_probe("127.0.0.1", args.status_port),
        },
    }
    if lens_enabled(report["services"]):
        report["endpoints"]["metrics_ui"] = http_probe("http://127.0.0.1:4318/")
    return report


def evaluate(report):
    """Turn the collected facts into a verdict, findings and next actions."""
    findings = []
    actions = []
    severity = "green"

    def escalate(level):
        order = {"green": 0, "amber": 1, "red": 2}
        nonlocal severity
        if order[level] > order[severity]:
            severity = level

    for warning in report.get("warnings", []):
        escalate("amber")
        findings.append(f"collector evidence incomplete: {warning}")
        actions.append("resolve the collector warning before certifying release health")

    report["lens_enabled"] = lens_enabled(report["services"])
    if report["lens_enabled"]:
        present = {service["service"] for service in report["services"]}
        for missing in sorted(LENS_SERVICES - present):
            escalate("amber")
            findings.append(f"optional service `{missing}` is missing")
            actions.append(f"check the optional Lens deployment for `{missing}`")

    for service in report["services"]:
        optional = service["service"] in LENS_SERVICES
        if optional and not report["lens_enabled"]:
            continue

        # The standalone Eve reader cannot take the game offline.
        level = "amber" if optional or service["service"] == "eve" else "red"
        if service["state"] != "running":
            escalate(level)
            findings.append(f"service `{service['service']}` is {service['state']}")
            actions.append(f"inspect `{service['service']}` before anything else")
        elif service["health"] == "unhealthy":
            escalate(level)
            findings.append(f"service `{service['service']}` reports unhealthy")
            actions.append(f"review the `{service['service']}` healthcheck output")
        elif service["health"] == "starting":
            escalate("amber")
            findings.append(f"service `{service['service']}` is still starting")
        restarts = service.get("restarts")
        uptime = service.get("uptime_seconds")
        window = report.get("window_seconds")
        if restarts and (uptime is None or window is None or uptime <= window):
            escalate("amber")
            findings.append(
                f"service `{service['service']}` restarted {restarts} time(s)"
            )
            actions.append(f"check why `{service['service']}` restarted")

    status = report.get("status")
    if report.get("status_error") == "interval":
        escalate("amber")
        findings.append("no status sample during the native query cooldown")
        actions.append("wait for the next scheduled status reading")
    elif not status:
        escalate("red")
        findings.append("the game server did not answer the status request")
        actions.append(
            "confirm the game service is accepting connections on the status port"
        )
    else:
        online = status.get("players_online")
        if online is not None:
            report["population"] = {
                "online": online,
                "peak": status.get("players_peak"),
            }
            census = ((report.get("logs") or {}).get("game") or {}).get("census")
            active = (census or {}).get("counts", {}).get("active")
            if active == 0:
                escalate("red")
                findings.append("the native census reports zero active bots")
                actions.append("check whether the bot population finished loading")
            elif active is not None and active < MIN_PLAYERS_ONLINE:
                escalate("amber")
                findings.append(f"only {active} bots are active in the native census")
            elif active is None and online < 1:
                escalate("red")
                findings.append(
                    "the public status reports zero online characters and the active bot count is unknown"
                )
                actions.append(
                    "check the native census and the visibility of hibernated bots"
                )
            elif active is None and online < MIN_PLAYERS_ONLINE:
                escalate("amber")
                findings.append(f"only {online} players are online")

    report.pop("grizzle_age_seconds", None)
    live = report.get("grizzle_live")
    if not live:
        escalate(
            "red"
            if any("brain worker unreadable" in w for w in report["warnings"])
            else "amber"
        )
        findings.append("no live Grizzle observation")
        actions.append("check the brain worker container and its SQLite state")
    else:
        observation = live.get("last_observation")
        age = None
        if observation is not None:
            try:
                age = int(datetime.now(UTC).timestamp() - float(observation))
            except (TypeError, ValueError, OverflowError):
                age = None
        if age is None or age < -5:
            escalate("amber")
            findings.append(
                "the live observation timestamp is unavailable or in the future"
            )
        elif age > 60:
            escalate("red")
            findings.append(f"the Grizzle observation is stale ({age}s old)")
            actions.append("confirm the brain worker is still consuming events")
        elif age is not None:
            report["grizzle_age_seconds"] = age

    persisted = report.get("grizzle_persisted")
    if not persisted:
        escalate("amber")
        findings.append(
            "persisted player progress is unavailable; durability is unverified"
        )
    if live and persisted:
        live_xp = live.get("xp")
        live_level = live.get("level")
        numbers = (
            live_xp,
            live_level,
            persisted.get("experience"),
            persisted.get("level"),
        )
        if not all(
            isinstance(value, (int, float)) and not isinstance(value, bool)
            for value in numbers
        ):
            escalate("amber")
            findings.append(
                "live or saved progress evidence is incomplete; comparison unavailable"
            )
        elif live_xp < persisted["experience"] or live_level < persisted["level"]:
            escalate("red")
            findings.append("live progress below persisted XP or level")
            actions.append("compare the player save path before the next restart")
        elif live_xp > persisted["experience"] or live_level > persisted["level"]:
            if recent_commit(report, persisted):
                findings.append("progress pending after a recent confirmed save")
            else:
                escalate("amber")
                findings.append("progress pending without a recent matching save")
                actions.append("check the last committed Grizzle save and database row")
        else:
            findings.append("persisted XP matches the live observation")

    previous = (report.get("history") or {}).get("last_recorded")
    if previous and live:
        report["since_last_record"] = {
            "xp": (live.get("xp") or 0) - (previous.get("xp") or 0),
            "level": (live.get("level") or 0) - (previous.get("level") or 0),
            "floor": ((live.get("position") or [None] * 3)[2] or 0)
            - ((previous.get("position") or [None] * 3)[2] or 0),
        }

    for name, probe in (report.get("endpoints") or {}).items():
        if not probe.get("reachable"):
            escalate("amber")
            findings.append(f"{name} is not reachable")
            actions.append(f"verify {name} before relying on it")

    for service, scan in (report.get("logs") or {}).items():
        if not scan:
            continue
        if scan["error_lines"] > 50:
            escalate("red")
            findings.append(f"{service} logged {scan['error_lines']} error lines")
            actions.append(f"read the top {service} error signatures")
        elif scan["error_lines"]:
            escalate("amber")
            findings.append(f"{service} logged {scan['error_lines']} error lines")
            actions.append(f"read the top {service} error signatures")
        if service == "brain" and not current_sample(
            report, service, scan.get("pulse_at"), 90
        ):
            escalate("amber")
            findings.append("brain worker pulse missing or stale")
            actions.append("check the worker loop and Docker log capture")
        save_health = scan.get("save_health") or {}
        if save_health.get("last_save_count") == 0:
            escalate("red")
            findings.append("the last player save wrote 0 players")
            actions.append("inspect the player save path before the next restart")
        clock = scan.get("log_clock") or {}
        skew = clock.get("skew_seconds")
        if skew is not None and abs(skew) > 300:
            escalate("amber")
            findings.append(
                f"{service} log timestamps are {skew}s away from the host clock "
                f"(newest entry {clock.get('newest_entry')})"
            )
            actions.append(
                f"check the {service} clock source: `docker logs --since` cannot "
                "window this deployment while the skew is present"
            )
        activity = scan.get("activity") or {}
        if activity.get("capRefused") not in (None, "0"):
            findings.append(
                f"the party cap refused {activity['capRefused']} group admissions since game start"
            )

    report["verdict"] = severity.upper()
    report["findings"] = findings
    report["next_actions"] = actions
    return report


def render(report):
    """Render the digest as Markdown."""
    lines = []
    lines.append(f"# Canary bots ops digest - {report['generated_at']}")
    lines.append("")
    lines.append(f"**Verdict: {report['verdict']}**")
    if not report.get("lens_enabled"):
        lines.append("Lens and ClickHouse are optional and disabled.")
    lines.append("")

    lines.append("## Services")
    lines.append("")
    lines.append("| Service | State | Health | Restarts | Uptime |")
    lines.append("|---|---|---|---|---|")
    for service in report["services"]:
        uptime = service.get("uptime_seconds")
        uptime_text = (
            "-" if uptime is None else f"{uptime // 3600}h{(uptime % 3600) // 60}m"
        )
        lines.append(
            f"| {service['service']} | {service['state']} | {service['health']} | "
            f"{service.get('restarts', '-')} | {uptime_text} |"
        )
    lines.append("")

    status = report.get("status") or {}
    if status:
        lines.append("## Server")
        lines.append("")
        lines.append(
            f"- Public status online: **{status.get('players_online')}** "
            f"(peak {status.get('players_peak')})"
        )
        lines.append(
            f"- Server uptime: {status.get('uptime_seconds')}s, "
            f"protocol {status.get('client_protocol')}, "
            f"version {status.get('server_version')}"
        )
        lines.append(f"- Monsters: {status.get('monsters')}")
        lines.append("")

    census = ((report.get("logs") or {}).get("game") or {}).get("census")
    if census:
        lines.extend(["## Population census", ""])
        lines.append(
            f"Native v{census['version']}, {census['state']}, sampled at "
            f"{census['sampled_at']} ({census['age_seconds']}s ago)."
        )
        counts = census["counts"]
        if counts:
            for field in COUNTERS:
                value = counts.get(field)
                lines.append(
                    f"- {field.replace('_', ' ')}: {value if value is not None else 'unknown'}"
                )
        lines.append("")

    lines.append("## Bot activity")
    lines.append("")
    activity = ((report.get("logs") or {}).get("game") or {}).get("activity") or {}
    for key, value in activity.items():
        if key.startswith("_"):
            continue
        lines.append(f"- {key}: {value}")
    lines.append("")

    lines.append("## Grizzle (65001)")
    lines.append("")
    live = report.get("grizzle_live") or {}
    persisted = report.get("grizzle_persisted") or {}
    lines.append("| Field | Live | Persisted |")
    lines.append("|---|---|---|")
    lines.append(f"| XP | {live.get('xp', '-')} | {persisted.get('experience', '-')} |")
    lines.append(
        f"| Level | {live.get('level', '-')} | {persisted.get('level', '-')} |"
    )
    lines.append(
        f"| Position | {live.get('position', '-')} | {persisted.get('position', '-')} |"
    )
    lines.append(
        f"| Health | {live.get('health', '-')} | {persisted.get('health', '-')} |"
    )
    lines.append(f"| Objective | {live.get('objective', '-')} | - |")
    lines.append(f"| Waypoint | {live.get('waypoint', '-')} | - |")
    lines.append("")
    since = report.get("since_last_record")
    if since:
        lines.append(
            f"Since the last monitor record: XP {since['xp']:+d}, "
            f"level {since['level']:+d}, floor {since['floor']:+d}."
        )
        lines.append("")

    lines.append("## Endpoints")
    lines.append("")
    lines.append("| Endpoint | Reachable | Status |")
    lines.append("|---|---|---|")
    for name, probe in (report.get("endpoints") or {}).items():
        status_code = probe.get("status") or ("open" if probe.get("reachable") else "-")
        lines.append(
            f"| {name} | {'yes' if probe.get('reachable') else 'no'} | {status_code} |"
        )
    lines.append("")

    lines.append("## Findings")
    lines.append("")
    if report["findings"]:
        for finding in report["findings"]:
            lines.append(f"- {finding}")
    else:
        lines.append("- nothing to report")
    lines.append("")

    lines.append("## Next actions")
    lines.append("")
    if report["next_actions"]:
        for action in report["next_actions"]:
            lines.append(f"- {action}")
    else:
        lines.append("- none required")
    lines.append("")

    logs = report.get("logs") or {}
    save_health = (logs.get("game") or {}).get("save_health") or {}
    if save_health:
        lines.append("## Save health")
        lines.append("")
        lines.append(
            f"- Last save wrote {save_health.get('last_save_count')} players "
            f"in {save_health.get('last_save_milliseconds')} ms"
        )
        lines.append("")

    for service, scan in (report.get("logs") or {}).items():
        clock = (scan or {}).get("log_clock") or {}
        if clock.get("skew_seconds") is not None:
            lines.append(
                f"The `{service}` log clock is {clock['skew_seconds']}s away "
                f"from the host clock (newest entry {clock.get('newest_entry')}). "
                "Log windows in this digest are applied on the application's own "
                "timestamps for that reason."
            )
            lines.append("")

    if any(scan and scan.get("error_lines") for scan in logs.values()):
        lines.append("## Error signatures")
        lines.append("")
        for service, scan in logs.items():
            if not scan or not scan.get("error_lines"):
                continue
            lines.append(
                f"**{service}** - {scan['error_lines']} error lines "
                f"in the last {scan['window_seconds']}s "
                f"({scan.get('lines_in_window', 0)} lines)"
            )
            lines.append("")
            for item in scan["top_signatures"]:
                lines.append(f"- ({item['count']}x) `{item['signature']}`")
            lines.append("")

    if report.get("warnings"):
        lines.append("## Collector warnings")
        lines.append("")
        for warning in report["warnings"]:
            lines.append(f"- {warning}")
        lines.append("")

    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--json", action="store_true", help="emit JSON instead of Markdown"
    )
    parser.add_argument("--out", type=str, help="write the digest to this file")
    parser.add_argument(
        "--window",
        default="30m",
        help="log window for the error scan, e.g. 30m, 2h, 1d",
    )
    parser.add_argument(
        "--history", default=DEFAULT_HISTORY, help="path to monitor-grizzle.jsonl"
    )
    parser.add_argument(
        "--status-port", type=int, default=STATUS_PORT, help="game status port"
    )
    parser.add_argument(
        "--status-journal",
        type=Path,
        help="record the scheduled TSQP attempt in a private WSL JSONL journal",
    )
    args = parser.parse_args()
    try:
        args.window_seconds = parse_duration(args.window)
    except ValueError as exc:
        parser.error(str(exc))

    report = evaluate(build_digest(args))
    rendered = (
        render(report)
        if not args.json
        else json.dumps(report, ensure_ascii=False, indent=2)
    )
    print(rendered)
    if args.out:
        parent = os.path.dirname(os.path.abspath(args.out))
        os.makedirs(parent, exist_ok=True)
        with open(args.out, "w", encoding="utf-8") as handle:
            handle.write(rendered)
    return 0


if __name__ == "__main__":
    sys.exit(main())
