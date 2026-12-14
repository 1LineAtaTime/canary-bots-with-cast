"""Read-only game and Brain metrics for the local operator monitor."""

import csv
import json
import math
import re
import socket
import sqlite3
import threading
import time
import xml.etree.ElementTree as ET
from collections import Counter, OrderedDict, defaultdict, deque
from collections.abc import Iterator, Sequence
from contextlib import contextmanager
from dataclasses import dataclass, field
from datetime import UTC, datetime
from http.client import HTTPConnection, HTTPException, HTTPSConnection
from itertools import islice, pairwise
from pathlib import Path
from typing import Any, NamedTuple
from urllib.parse import urlsplit
from zoneinfo import ZoneInfo

from .analytics_history import RETENTION, Sample, Source, TrajectoryHistory
from .monitor_learning import learning_lesson, learning_report
from .population_census import COUNTERS, MAX_AGE, choose_census
from .store import USD, Store

MAX_BOTS = 1500
MAX_EPISODES = 5000
MAX_WORLD_FRAMES = 96
MAX_BRAIN_TRACKS = 256
MAX_BRAIN_POINTS = 360
MAX_PUBLIC_BODY = 512 * 1024
BRAIN_FRESH_SECONDS = 10
MAP_POLL_SECONDS = 30
STATUS_POLL_SECONDS = 10
NATIVE_STATUS_MAX_AGE = 2 * STATUS_POLL_SECONDS
WORLD_MAP_MAX_AGE = 120
POPULATION_MAX_AGE = MAX_AGE
MAX_WINDOW_SECONDS = 7 * 86400
MONTH_TIMEZONE = "America/Sao_Paulo"
CODE = re.compile(r"[a-zA-Z0-9_.:-]{1,64}")
EPISODE_TYPES = {"hunt", "retreat", "resupply", "target", "hold", "follow", "continue"}
USAGE_COLUMNS = (
    "attempts",
    "settled",
    "unsettled",
    "recorded_errors",
    "timeouts",
    "spent_nanousd",
    "reserved_nanousd",
    "input_tokens",
    "output_tokens",
    "elapsed_total",
    "elapsed_samples",
)


class MapBot(NamedTuple):
    name: str
    level: int
    vocation: int
    position: tuple[int, int, int]


class MapFrame(NamedTuple):
    at: float
    bots: dict[str, MapBot]
    truncated: bool


def _optional_int(value: Any, lower: int = 0, upper: int = 2**53 - 1) -> int | None:
    return value if type(value) is int and lower <= value <= upper else None


def _timestamp(value: Any) -> float | None:
    if type(value) in (int, float) and 0 < value < 4_102_444_800:
        return float(value)
    return None


def _is_current(
    now: float, last_at: float | None, max_age: float, available: bool
) -> bool:
    return available and last_at is not None and -10 <= now - last_at <= max_age


def _source_status(
    source: str, now: float, last_at: float | None, max_age: float, available: bool
) -> dict[str, Any]:
    state = "unavailable"
    if last_at is not None:
        state = "current" if _is_current(now, last_at, max_age, available) else "stale"
    return {"id": source, "state": state, "last_at": last_at}


def _code(value: Any) -> str | None:
    return value if isinstance(value, str) and CODE.fullmatch(value) else None


def _name(value: Any) -> str | None:
    if isinstance(value, str) and 0 < len(value) <= 96 and value.isprintable():
        return value
    return None


def _position(value: Any) -> tuple[int, int, int] | None:
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        return None
    x, y, z = (
        _optional_int(value[0], upper=65535),
        _optional_int(value[1], upper=65535),
        _optional_int(value[2], upper=15),
    )
    return (x, y, z) if x is not None and y is not None and z is not None else None


def _hunt_names(path: Path | None) -> dict[str, str]:
    if path is None:
        return {}
    try:
        with path.open(encoding="utf-8-sig", newline="") as source:
            contents = source.read(MAX_PUBLIC_BODY + 1)
        if len(contents) > MAX_PUBLIC_BODY:
            return {}
        return {
            f"hunt:{identifier}": name
            for row in csv.DictReader(contents.splitlines())
            if re.fullmatch(r"[0-9]{1,10}", identifier := row.get("id") or "")
            and (name := _name(row.get("name"))) is not None
        }
    except (OSError, UnicodeError, csv.Error):
        return {}


def _check_window(seconds: int) -> None:
    if type(seconds) is not int or not 60 <= seconds <= MAX_WINDOW_SECONDS:
        raise ValueError("analytics window must be between one minute and seven days")


def _month(at: float) -> str:
    return datetime.fromtimestamp(at, ZoneInfo(MONTH_TIMEZONE)).strftime("%Y-%m")


@contextmanager
def _read_db(path: Path) -> Iterator[sqlite3.Connection]:
    # Do not instantiate a Store or use its writer connection for a dashboard read.
    if path.is_symlink():
        raise ValueError("analytics database must not be a symlink")
    db = sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True, timeout=0.2)
    deadline = time.monotonic() + 0.8
    try:
        db.execute("PRAGMA query_only=ON")
        # Grouping large windows must work in the monitor's read-only container.
        db.execute("PRAGMA temp_store=MEMORY")
        db.set_progress_handler(lambda: int(time.monotonic() >= deadline), 1000)
        db.execute("BEGIN")
        db.row_factory = sqlite3.Row
        yield db
    finally:
        db.close()


def _usage_totals(counts: Counter[str]) -> dict[str, int | None]:
    metrics: dict[str, int | None] = {name: counts[name] for name in USAGE_COLUMNS[:-2]}
    metrics["avg_latency_ms"] = (
        round(counts["elapsed_total"] / counts["elapsed_samples"])
        if counts["elapsed_samples"]
        else None
    )
    return metrics


def _unavailable_usage() -> dict[str, Any]:
    # Preserve the shape for older dashboards. A missing ledger is not zero spend.
    return {
        "available": False,
        "totals": dict.fromkeys(_usage_totals(Counter())),
        "endpoints": [],
        "buckets": [],
        "budget": {
            "month": None,
            "cap": None,
            "spent": None,
            "reserved": None,
            "reserved_prior_nanousd": None,
            "available": None,
        },
        "errors": {"timeouts": None, "other_recorded": None},
    }


def _usage(
    db: sqlite3.Connection, start: float, now: float, width: int, cap: int
) -> dict[str, Any]:
    params = {
        "start": start,
        "now": now,
        "width": width,
        "first": _month(start),
        "last": _month(now),
    }
    rows = db.execute(
        """
        WITH requests_in_window AS (
          SELECT CAST((q.created - :start) / :width AS INTEGER) AS bucket,
            CASE
                WHEN q.endpoint = 'decisions' OR q.endpoint LIKE '%:decisions%' THEN 'decisions'
                WHEN q.endpoint = 'responses' OR q.endpoint LIKE '%:responses%' THEN 'responses'
                ELSE 'other'
            END AS endpoint,
            q.spent, q.reserved, r.data AS diagnostic,
            json_extract(r.data, '$.error') AS error
          FROM requests q LEFT JOIN records r ON r.kind='request' AND r.key=q.id
          WHERE q.month BETWEEN :first AND :last AND q.created >= :start AND q.created <= :now
        )
        SELECT bucket, endpoint, count(*) AS attempts, count(spent) AS settled,
            count(*)-count(spent) AS unsettled, count(error) AS recorded_errors,
            sum(CASE WHEN lower(error) LIKE '%timeout%' THEN 1 ELSE 0 END) AS timeouts,
            coalesce(sum(spent),0) AS spent_nanousd,
            sum(CASE WHEN spent IS NULL THEN reserved ELSE 0 END) AS reserved_nanousd,
            sum(CASE WHEN json_type(diagnostic,'$.usage.input_tokens')='integer'
                THEN json_extract(diagnostic,'$.usage.input_tokens') ELSE 0 END) AS input_tokens,
            sum(CASE WHEN json_type(diagnostic,'$.usage.output_tokens')='integer'
                THEN json_extract(diagnostic,'$.usage.output_tokens') ELSE 0 END) AS output_tokens,
            sum(CASE WHEN json_type(diagnostic,'$.elapsed_ms')='integer'
                THEN json_extract(diagnostic,'$.elapsed_ms') ELSE 0 END) AS elapsed_total,
            count(CASE WHEN json_type(diagnostic,'$.elapsed_ms')='integer' THEN 1 END) AS elapsed_samples
        FROM requests_in_window GROUP BY bucket,endpoint
        """,
        params,
    )
    total: Counter[str] = Counter()
    by_endpoint: dict[str, Counter[str]] = {
        endpoint: Counter() for endpoint in ("decisions", "responses", "other")
    }
    buckets: list[dict[str, Counter[str]]] = [
        {} for _ in range(math.ceil((now - start) / width))
    ]
    for row in rows:
        # A request exactly on the right edge belongs to the last bucket.
        counts = Counter({name: row[name] for name in USAGE_COLUMNS})
        total.update(counts)
        by_endpoint[row["endpoint"]].update(counts)
        buckets[min(row["bucket"], len(buckets) - 1)].setdefault(
            row["endpoint"], Counter()
        ).update(counts)
    # Prior liabilities are a subset of all open reservations, as in Store.budget.
    spent, reserved, prior = db.execute(
        """SELECT coalesce(sum(CASE WHEN month=:last THEN spent ELSE 0 END),0),
            coalesce(sum(CASE WHEN spent IS NULL THEN reserved ELSE 0 END),0),
            coalesce(sum(CASE WHEN spent IS NULL AND month<:last THEN reserved ELSE 0 END),0)
            FROM requests""",
        params,
    ).fetchone()
    return {
        "available": True,
        "totals": _usage_totals(total),
        "endpoints": [
            {"endpoint": endpoint, **_usage_totals(counts)}
            for endpoint, counts in by_endpoint.items()
        ],
        "buckets": [
            {
                "at": start + index * width,
                **_usage_totals(sum(bucket.values(), Counter())),
                "endpoints": {
                    endpoint: _usage_totals(bucket.get(endpoint, Counter()))
                    for endpoint in by_endpoint
                },
            }
            for index, bucket in enumerate(buckets)
        ],
        "budget": {
            "month": params["last"],
            "cap": cap,
            "spent": spent,
            "reserved": reserved,
            "reserved_prior_nanousd": prior,
            "available": max(0, cap - spent - reserved),
        },
        "errors": {
            "timeouts": total["timeouts"],
            "other_recorded": total["recorded_errors"] - total["timeouts"],
        },
    }


@dataclass
class _ActionResults:
    outcomes: Counter[str] = field(default_factory=Counter)
    scored: int = 0
    reward_sum: float = 0.0

    def report(self, action: str) -> dict[str, Any]:
        completed = self.outcomes["completed"]
        failed = self.outcomes["failed"]
        resolved = completed + failed
        return {
            "action": action,
            "count": self.outcomes.total(),
            "completed": completed,
            "failed": failed,
            "completion_rate": completed / resolved if resolved else None,
            "scored": self.scored,
            "mean_reward": self.reward_sum / self.scored if self.scored else None,
            "outcomes": dict(self.outcomes),
        }


def _episodes(
    db: sqlite3.Connection, start: float, now: float, bot: int | None = None
) -> dict[str, Any]:
    rows = db.execute(
        """
        SELECT json_extract(data,'$.bot') AS bot,
            json_extract(data,'$.candidate') AS candidate,
            json_extract(data,'$.status') AS status,
            json_extract(data,'$.reason') AS reason,
            json_extract(data,'$.started') AS started,
            json_extract(data,'$.metrics.xp_delta') AS xp_delta,
            json_extract(data,'$.metrics.defeats_delta') AS defeats_delta,
            json_extract(data,'$.metrics.retreat_arrived') AS arrived,
            json_extract(data,'$.metrics.retreat_protected') AS protected,
            json_extract(data,'$.terminal') AS terminal,
            CASE WHEN json_type(data,'$.reward') IN ('integer','real')
                AND json_extract(data,'$.status') IN ('completed','failed')
                AND coalesce(json_extract(data,'$.terminal'),1)=1
                THEN json_extract(data,'$.reward') END AS reward
        FROM records WHERE kind='episode'
           AND json_valid(data)
           AND json_extract(data,'$.started') BETWEEN :start AND :now
           AND (:bot IS NULL OR json_extract(data,'$.bot')=:bot)
        ORDER BY started DESC,key DESC
        """,
        {"start": start, "now": now, "bot": bot},
    )
    actions: defaultdict[str, _ActionResults] = defaultdict(_ActionResults)
    outcomes: Counter[str] = Counter()
    reasons: Counter[str] = Counter()
    recent: list[dict[str, Any]] = []
    oldest_at = None
    temple_arrivals = protected_arrivals = 0
    # Store.prune retains open tasks even beyond the normal history limit.
    # Stream every retained row, keeping only the most recent 40 details.
    for row in rows:
        oldest_at = row["started"]
        candidate = _code(row["candidate"])
        kind = (candidate or "other").split(":", 1)[0]
        action = kind if kind in EPISODE_TYPES else "other"
        status = _code(row["status"]) or "unknown"
        reason = _code(row["reason"])
        reward = row["reward"]
        reward = reward if type(reward) in (int, float) and 0 <= reward <= 1 else None
        if (
            action == "retreat"
            and status == "completed"
            and reason == "temple_reached"
            and row["terminal"] == 1
            and row["arrived"] == 1
        ):
            temple_arrivals += 1
            protected_arrivals += int(row["protected"] == 1)
        result = actions[action]
        result.outcomes[status] += 1
        outcomes[status] += 1
        if reason is not None:
            reasons[reason] += 1
        if reward is not None:
            result.scored += 1
            result.reward_sum += reward
        if len(recent) < 40:
            recent.append(
                {
                    "bot": _optional_int(row["bot"], 1, 2**32 - 1),
                    "candidate": candidate,
                    "action": action,
                    "status": status,
                    "reason": reason,
                    "started": row["started"],
                    "reward": reward,
                    "xp_delta": row["xp_delta"]
                    if type(row["xp_delta"]) in (int, float)
                    else None,
                    "defeats_delta": row["defeats_delta"]
                    if type(row["defeats_delta"]) in (int, float)
                    else None,
                }
            )
    reports = [result.report(action) for action, result in actions.items()]
    reports.sort(key=lambda item: item["count"], reverse=True)
    # Store.prune shares one cap across all bots and leaves no deletion marker.
    # At the cap, even a smaller filtered sample may have lost older outcomes.
    retained = db.execute(
        "SELECT count(*) FROM (SELECT 1 FROM records WHERE kind='episode' LIMIT ?)",
        (MAX_EPISODES,),
    ).fetchone()[0]
    return {
        "total": outcomes.total(),
        "temple_arrivals": temple_arrivals,
        "protected_arrivals": protected_arrivals,
        "retreats": actions["retreat"].outcomes.total() if "retreat" in actions else 0,
        "completed_hunts": actions["hunt"].outcomes["completed"]
        if "hunt" in actions
        else 0,
        "rewarded": sum(result.scored for result in actions.values()),
        "oldest_at": oldest_at,
        "truncated": retained >= MAX_EPISODES,
        "actions": reports,
        "outcomes": [
            {"status": key, "count": count} for key, count in outcomes.most_common()
        ],
        "reasons": [
            {"reason": key, "count": count} for key, count in reasons.most_common(8)
        ],
        "recent": recent,
    }


def _brain_bots(db: sqlite3.Connection, now: float) -> tuple[list[dict[str, Any]], int]:
    observed = int(
        db.execute(
            "SELECT count(*) FROM records WHERE kind='status' AND json_type(data,'$.last_observation') IN ('integer','real')"
        ).fetchone()[0]
    )
    rows = db.execute(
        """SELECT key,data FROM records WHERE kind='status'
           ORDER BY json_extract(data,'$.last_observation') DESC,key LIMIT ?""",
        (MAX_BOTS,),
    )
    bots = []
    for row in rows:
        key = row["key"]
        if not isinstance(key, str) or not re.fullmatch(r"[0-9]{1,10}", key):
            continue
        identifier = _optional_int(int(key), 1, 2**32 - 1)
        if identifier is None:
            continue
        data = json.loads(row["data"])
        if not isinstance(data, dict):
            continue
        last = _timestamp(data.get("last_observation"))
        fresh = last is not None and 0 <= now - last <= BRAIN_FRESH_SECONDS
        eligible = data.get("eligible")
        bots.append(
            {
                "key": f"brain:{identifier}",
                "id": identifier,
                "name": _name(data.get("name")),
                "level": _optional_int(data.get("level"), 1),
                "vocation": _optional_int(data.get("vocation")),
                "position": _position(data.get("position")),
                "state": _code(data.get("state")),
                "objective": _code(data.get("objective")),
                "xp": _optional_int(data.get("xp")),
                "health": _optional_int(data.get("health"), upper=100),
                "potions": _optional_int(data.get("potions")),
                "defeats": _optional_int(data.get("objective_defeats")),
                "last_observation": last,
                "fresh": fresh,
                "in_world_map": False,
                "source": "brain_live" if fresh else "brain_last",
                "autonomous": data.get("autonomous") is True,
                "learning": data.get("learning") is True,
                "eligible": [value for item in eligible[:32] if (value := _code(item))]
                if isinstance(eligible, list)
                else [],
                "error": _code(data.get("fallback")),
            }
        )
    return bots, observed


def _read_map(url: str) -> MapFrame:
    address = urlsplit(url)
    if (
        address.scheme not in {"http", "https"}
        or not address.hostname
        or address.username is not None
        or address.password is not None
        or address.fragment
    ):
        raise ValueError("invalid world map address")
    connection_type = HTTPConnection if address.scheme == "http" else HTTPSConnection
    connection = connection_type(address.hostname, address.port, timeout=1.5)
    try:
        destination = address.path or "/"
        if address.query:
            destination += "?" + address.query
        connection.request("GET", destination, headers={"Accept": "application/json"})
        response = connection.getresponse()
        if response.status != 200:
            raise ValueError("world map unavailable")
        payload = response.read(MAX_PUBLIC_BODY + 1)
    finally:
        connection.close()
    if len(payload) > MAX_PUBLIC_BODY:
        raise ValueError("world map exceeded payload limit")
    data = json.loads(payload)
    if not isinstance(data, dict) or data.get("error"):
        raise ValueError("invalid world map payload")
    stamp, markers = _timestamp(data.get("t")), data.get("markers")
    if stamp is None or not isinstance(markers, list):
        raise ValueError("invalid world map roster")
    bots: dict[str, MapBot] = {}
    for row in markers[:MAX_BOTS]:
        if not isinstance(row, list) or len(row) != 6:
            continue
        name, level, voc, position = (
            _name(row[0]),
            _optional_int(row[1], 1),
            _optional_int(row[2]),
            _position(row[3:]),
        )
        if (
            name is not None
            and level is not None
            and voc is not None
            and position is not None
        ):
            bots[name.casefold()] = MapBot(name, level, voc, position)
    return MapFrame(stamp, bots, len(markers) > MAX_BOTS)


def _read_native(address: tuple[str, int]) -> dict[str, Any]:
    payload = bytearray()
    deadline = time.monotonic() + 1.5
    with socket.create_connection(address, timeout=1.5) as connection:
        connection.sendall(b"\x06\x00\xff\xffinfo")
        while len(payload) <= MAX_PUBLIC_BODY and not payload.endswith(b"</tsqp>"):
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("native status deadline")
            connection.settimeout(remaining)
            chunk = connection.recv(16384)
            if not chunk:
                break
            payload.extend(chunk)
    if (
        len(payload) > MAX_PUBLIC_BODY
        or b"<!DOCTYPE" in payload
        or b"<!ENTITY" in payload
    ):
        raise ValueError("invalid native status frame")
    root = ET.fromstring(payload)
    players, server, monsters = (
        root.find("players"),
        root.find("serverinfo"),
        root.find("monsters"),
    )
    if root.tag != "tsqp" or players is None or server is None:
        raise ValueError("native player counts unavailable")
    return {
        "online": int(players.attrib["online"]),
        "peak": int(players.get("peak", "0")),
        "uptime": int(server.get("uptime", "0")),
        "version": _code(server.get("version")),
        "protocol": _code(server.get("client")),
        "monsters": int(monsters.get("total", "0")) if monsters is not None else None,
    }


def _population_sample(line: str) -> tuple[float, str] | None:
    if "[BotPopulation]" not in line and "[BotHibernation]" not in line:
        return None
    if line.startswith("{"):
        try:
            data = json.loads(line)
            line = data["log"]
            if not isinstance(line, str):
                return None
            at = datetime.fromisoformat(data["time"]).timestamp()
        except (AttributeError, OverflowError, KeyError, TypeError, ValueError):
            return None
    elif line.startswith("[") and len(line) >= 20:
        try:
            # The Canary application uses year-day-month in its UTC container log.
            at = (
                datetime.strptime(line[1:20], "%Y-%d-%m %H:%M:%S")
                .replace(tzinfo=UTC)
                .timestamp()
            )
        except ValueError:
            return None
    elif re.match(r"\d{4}-\d{2}-\d{2}T", line):
        try:
            at = datetime.fromisoformat(line.split(maxsplit=1)[0]).timestamp()
        except ValueError:
            return None
    else:
        return None
    return at, line


def _read_hibernation(path: Path, now: float) -> dict[str, Any]:
    if path.is_symlink():
        return {}
    try:
        paths = (
            [path]
            if path.is_file()
            else sorted(
                (p for p in path.glob("*.log") if not p.is_symlink() and p.is_file()),
                key=lambda p: p.stat().st_mtime,
                reverse=True,
            )[:4]
        )
        samples = []
        for item in paths:
            stat = item.stat()
            with item.open("rb") as log:
                log.seek(max(0, stat.st_size - 128 * 1024))
                lines = log.read(128 * 1024).decode(errors="replace").splitlines()
            for line in lines:
                if (sample := _population_sample(line)) is not None:
                    samples.append(sample)
        latest = choose_census(samples, now)
        if latest:
            at, counts, _ = latest
            return {**counts, "hibernation_at": at}
    except OSError:
        pass
    return {}


def _progress(
    logs: Path | None, now: float, bot: dict[str, Any]
) -> tuple[float | None, int | None]:
    """Compare only a fresh post-save observation with a continuous log feed."""
    if logs is None or logs.is_symlink():
        return None, None
    path = (logs if logs.is_dir() else logs.parent) / "progress-65001.json"
    try:
        if path.is_symlink() or not path.is_file() or path.stat().st_size > 512:
            return None, None
        with path.open("rb") as source:
            record = json.loads(source.read(512))
        started = _timestamp(record["started_at"])
        through = _timestamp(record["through"])
        saved = _timestamp(record["saved_at"])
        xp = _optional_int(record["xp"])
    except (OSError, ValueError, KeyError, TypeError):
        return None, None
    if (
        started is None
        or saved is None
        or through is None
        or xp is None
        or not started <= saved <= through <= now
        or now - through > 45
    ):
        return None, None
    live = _optional_int(bot["xp"])
    if not bot["fresh"] or bot["last_observation"] < saved or live is None or live < xp:
        return saved, None
    return saved, live - xp


def _merge_roster(
    bots: list[dict[str, Any]], frame: MapFrame | None
) -> list[dict[str, Any]]:
    positions = dict(frame.bots) if frame is not None else {}
    for bot in bots:
        name = bot["name"]
        item = positions.pop(name.casefold(), None) if name else None
        if item is not None:
            bot.update(
                in_world_map=True,
                world_map_position=item.position,
                vocation=item.vocation,
            )
            if not bot["fresh"]:
                bot.update(position=item.position, source="world_map")
    bots.extend(
        {
            "key": f"world:{item.name}",
            "id": None,
            "name": item.name,
            "level": item.level,
            "vocation": item.vocation,
            "position": item.position,
            "state": None,
            "objective": None,
            "xp": None,
            "health": None,
            "last_observation": None,
            "fresh": False,
            "in_world_map": True,
            "source": "world_map",
            "autonomous": False,
            "learning": False,
        }
        for item in positions.values()
    )
    return sorted(
        bots,
        key=lambda bot: (not bot["fresh"], (bot["name"] or "").casefold(), bot["key"]),
    )


class Analytics:
    """Read bounded worker snapshots and the optional local game feeds."""

    def __init__(
        self,
        store: Store | Path,
        ledger: Store | Path | None = None,
        *,
        cap_nanousd: int | None = None,
        status_address: tuple[str, int] | None = None,
        world_map_url: str | None = None,
        game_logs: Path | None = None,
        history_path: Path | None = None,
        hunt_catalog: Path | None = None,
        snapshot_max_age: float | None = None,
    ) -> None:
        self.state_path = store.path if isinstance(store, Store) else store
        ledger_source = ledger or store
        self.ledger_path = (
            ledger_source.path if isinstance(ledger_source, Store) else ledger_source
        )
        self.cap = (
            cap_nanousd
            if cap_nanousd is not None
            else (ledger_source.cap if isinstance(ledger_source, Store) else 50 * USD)
        )
        self.status_address, self.world_map_url = status_address, world_map_url
        self.game_logs = game_logs
        if snapshot_max_age is not None and (
            not math.isfinite(snapshot_max_age) or snapshot_max_age <= 0
        ):
            raise ValueError("snapshot max age must be positive and finite")
        self.snapshot_max_age = snapshot_max_age
        self.hunt_names = _hunt_names(hunt_catalog)
        if history_path is not None and any(
            history_path.resolve() == source.resolve()
            or history_path.exists()
            and source.exists()
            and history_path.samefile(source)
            for source in (self.state_path, self.ledger_path)
        ):
            raise ValueError("history database must be separate from state and ledger")
        self._history = (
            TrajectoryHistory(history_path) if history_path is not None else None
        )
        self._history_available = self._history is not None
        self._lock = threading.Lock()
        self._map_history: deque[MapFrame] = deque(maxlen=MAX_WORLD_FRAMES)
        self._brain_tracks: OrderedDict[int, deque[dict[str, Any]]] = OrderedDict()
        self._map_next_poll = self._status_next_poll = self._log_next_poll = 0.0
        self._map_available = self._status_available = False
        self._population_available = False
        self._native_at: float | None = None
        self._native: dict[str, Any] = {}
        self._hibernation: dict[str, Any] = {}

    def _sample_brain(self, bots: list[dict[str, Any]]) -> None:
        with self._lock:
            for bot in bots:
                if not bot["fresh"] or bot["position"] is None:
                    continue
                identifier, stamp = bot["id"], bot["last_observation"]
                track = self._brain_tracks.get(identifier)
                if track is None:
                    if len(self._brain_tracks) >= MAX_BRAIN_TRACKS:
                        self._brain_tracks.popitem(last=False)
                    track = self._brain_tracks[identifier] = deque(
                        maxlen=MAX_BRAIN_POINTS
                    )
                if not track or stamp - track[-1]["at"] >= 4:
                    track.append(
                        {
                            "at": stamp,
                            **{
                                name: bot[name]
                                for name in (
                                    "position",
                                    "xp",
                                    "health",
                                    "objective",
                                    "defeats",
                                )
                            },
                        }
                    )
                    self._brain_tracks.move_to_end(identifier)

    def _capture(
        self, bots: list[dict[str, Any]], frame: MapFrame | None, now: float
    ) -> None:
        self._sample_brain(bots)
        if self._history is None:
            return
        brain = islice(
            (
                Sample(
                    str(bot["id"]),
                    bot["last_observation"],
                    bot["position"],
                    bot["xp"],
                    bot["health"],
                    bot["objective"],
                    bot["defeats"],
                )
                for bot in bots
                if bot["fresh"] and bot["position"] is not None
            ),
            MAX_BRAIN_TRACKS,
        )
        map_at = None
        map_points: list[Sample] = []
        if frame is not None and -10 <= now - frame.at <= 120:
            map_at = frame.at
            map_points = [
                Sample(name, frame.at, bot.position) for name, bot in frame.bots.items()
            ]
        try:
            self._history.capture(now, brain, map_at, map_points)
            self._history_available = True
        except (OSError, sqlite3.Error):
            self._history_available = False

    def _history_points(
        self, source: Source, key: str, now: float
    ) -> list[dict[str, Any]]:
        if self._history is None:
            return []
        try:
            return self._history.points(source, key, now)
        except (OSError, sqlite3.Error):
            self._history_available = False
            return []

    def sample(self) -> None:
        """Keep observed paths while the monitor runs, even with no browser open."""
        _, frame = self._feeds()
        now = time.time()
        with _read_db(self.state_path) as db:
            bots, _ = _brain_bots(db, now)
        self._capture(bots, frame, now)

    def _feeds(self) -> tuple[dict[str, Any], MapFrame | None]:
        with self._lock:
            now = time.monotonic()
            if self.status_address is not None and now >= self._status_next_poll:
                self._status_next_poll = now + STATUS_POLL_SECONDS
                try:
                    self._native = _read_native(self.status_address)
                    self._native_at = time.time()
                    self._status_available = True
                except (OSError, ValueError, KeyError, ET.ParseError):
                    self._status_available = False
            if self.world_map_url is not None and now >= self._map_next_poll:
                self._map_next_poll = now + MAP_POLL_SECONDS
                try:
                    frame = _read_map(self.world_map_url)
                    if not self._map_history or frame.at > self._map_history[-1].at:
                        self._map_history.append(frame)
                    self._map_available = True
                except (OSError, ValueError, HTTPException):
                    self._map_available = False
            if self.game_logs is not None and now >= self._log_next_poll:
                self._log_next_poll = now + STATUS_POLL_SECONDS
                census = _read_hibernation(self.game_logs, time.time())
                self._population_available = bool(census)
                if census:
                    self._hibernation = census
            census_at = _timestamp(self._hibernation.get("hibernation_at"))
            census_current = _is_current(
                time.time(), census_at, POPULATION_MAX_AGE, self._population_available
            )
            current = self._hibernation if census_current else {}
            population_state = (
                "current" if census_current else "stale" if census_at else "unavailable"
            )
            if census_current and not current["available"]:
                population_state = "unavailable"
            latest = self._map_history[-1] if self._map_history else None
            return {
                "online": None,
                "peak": None,
                "uptime": None,
                "version": None,
                **{name: current.get(name) for name in COUNTERS},
                "hibernating": current.get("hibernated"),
                "tracked_bots": current.get("active"),
                "real_players": current.get("humans"),
                "legacy_tracked": current.get("legacy_tracked"),
                "legacy_awake": current.get("legacy_awake"),
                "legacy_hibernated": current.get("legacy_hibernated"),
                "population_version": self._hibernation.get("version"),
                "population_state": population_state,
                "population_reason": current.get("reason"),
                "hibernation_at": census_at,
                **(self._native if self._status_available else {}),
                "status_configured": self.status_address is not None,
                "map_configured": self.world_map_url is not None,
                "status_available": self._status_available,
                "status_sample_at": self._native_at,
                "map_available": self._map_available,
                "population_available": population_state == "current",
                "map_sample_at": latest.at if latest else None,
                "selected_count": len(latest.bots) if latest else None,
                "map_truncated": latest.truncated if latest else False,
            }, latest

    def _brain_source_at(self, now: float) -> float | None:
        try:
            with _read_db(self.state_path) as db:
                if self.snapshot_max_age is not None:
                    db.execute("SELECT 1 FROM records LIMIT 1").fetchone()
                    return _timestamp(self.state_path.stat().st_mtime)
                latest = db.execute(
                    """
                    SELECT MAX(observed)
                    FROM (
                        SELECT CASE WHEN JSON_VALID(data) THEN
                            CASE WHEN JSON_TYPE(data, '$.last_observation')
                                IN ('integer', 'real')
                                THEN JSON_EXTRACT(data, '$.last_observation')
                            END
                        END AS observed
                        FROM records WHERE kind = 'status'
                        LIMIT ?
                    )
                    WHERE observed > 0 AND observed <= ?
                    """,
                    (MAX_BOTS, now + 10),
                ).fetchone()
                return _timestamp(latest[0])
        except (OSError, ValueError, sqlite3.Error):
            return None

    def live_status(self) -> dict[str, Any]:
        """Describe the provenance and freshness of the monitor's read-only feeds."""
        world, _ = self._feeds()
        now = time.time()
        brain_at = self._brain_source_at(now)
        return {
            "at": now,
            "sources": [
                _source_status(
                    "brain",
                    now,
                    brain_at,
                    self.snapshot_max_age or BRAIN_FRESH_SECONDS,
                    brain_at is not None,
                ),
                _source_status(
                    "game",
                    now,
                    world["status_sample_at"],
                    NATIVE_STATUS_MAX_AGE,
                    world["status_available"],
                ),
                _source_status(
                    "world_map",
                    now,
                    world["map_sample_at"],
                    WORLD_MAP_MAX_AGE,
                    world["map_available"],
                ),
                {
                    "id": "population",
                    "state": world["population_state"],
                    "last_at": world["hibernation_at"],
                },
            ],
        }

    def _read_usage(
        self, state_db: sqlite3.Connection, start: float, now: float, width: int
    ) -> dict[str, Any]:
        try:
            if self.snapshot_max_age is not None and not _is_current(
                now,
                _timestamp(self.ledger_path.stat().st_mtime),
                self.snapshot_max_age,
                True,
            ):
                return _unavailable_usage()
            if self.state_path == self.ledger_path:
                return _usage(state_db, start, now, width, self.cap)
            with _read_db(self.ledger_path) as ledger_db:
                return _usage(ledger_db, start, now, width, self.cap)
        except (OSError, ValueError, sqlite3.Error):
            # A separate ledger is authoritative even if the state has requests.
            return _unavailable_usage()

    def overview(self, window_seconds: int = 3600) -> dict[str, Any]:
        _check_window(window_seconds)
        world, frame = self._feeds()
        now = time.time()
        start = now - window_seconds
        width = next(
            seconds
            for seconds in (60, 300, 900, 1800, 3600, 7200, 14400, 21600)
            if math.ceil(window_seconds / seconds) <= 48
        )
        with _read_db(self.state_path) as state_db:
            bots, observed = _brain_bots(state_db, now)
            episodes = _episodes(state_db, start, now)
            usage = self._read_usage(state_db, start, now, width)
        for bot in bots:
            if bot["id"] == 65001:
                bot["checkpoint_at"], bot["pending_xp"] = _progress(
                    self.game_logs, now, bot
                )
        self._capture(bots, frame, now)
        with self._lock:
            brain_tracks = sum(len(track) > 1 for track in self._brain_tracks.values())
            map_frames = len(self._map_history)
        return {
            "at": now,
            "window": {
                "start": start,
                "end": now,
                "seconds": window_seconds,
                "bucket_seconds": width,
            },
            "world": world,
            "coverage": {
                "brain_observed": observed,
                "brain_fresh": sum(bot["fresh"] for bot in bots),
                "world_map_bots": len(frame.bots) if frame else None,
                "brain_truncated": observed > MAX_BOTS,
                "brain_track_bots": brain_tracks,
                "world_map_history_frames": map_frames,
                "history_enabled": self._history is not None,
                "history_available": self._history_available,
                "brain_history_seconds": RETENTION["brain"] if self._history else None,
                "world_map_history_seconds": RETENTION["map"]
                if self._history
                else None,
            },
            "bots": _merge_roster(bots, frame),
            "usage": usage,
            "episodes": episodes,
        }

    def learning(self, window: int, bot: int | None = None) -> dict[str, Any]:
        _check_window(window)
        if bot is not None and _optional_int(bot, 1, 2**32 - 1) is None:
            raise ValueError("invalid learning bot")
        now = time.time()
        with _read_db(self.state_path) as db:
            report = learning_report(db, now, window, bot)
        for entry in report["policy"] + report["episodes"]:
            entry["hunt_name"] = self.hunt_names.get(entry["action"])
        return report

    def lesson(self, bot: int, context: str, action: str) -> dict[str, Any] | None:
        with _read_db(self.state_path) as db:
            report = learning_lesson(db, time.time(), bot, context, action)
        if report is not None:
            report["policy"]["hunt_name"] = self.hunt_names.get(action)
        return report

    def trajectory(
        self, bot: str, samples: Sequence[dict[str, Any]] = ()
    ) -> dict[str, Any]:
        source, _, key = bot.partition(":")
        if (
            source == "brain"
            and re.fullmatch(r"[1-9][0-9]{0,9}", key)
            and int(key) < 2**32
        ):
            identifier: int | None = int(key)
        elif source == "world" and _name(key) is not None:
            identifier = None
        else:
            raise ValueError("invalid analytics bot key")
        now = time.time()
        telemetry: dict[str, Any] = {}
        episodes = None
        if identifier is not None:
            with _read_db(self.state_path) as db:
                row = db.execute(
                    "SELECT data FROM records WHERE kind='status' AND key=?", (key,)
                ).fetchone()
                if row is not None:
                    telemetry = json.loads(row["data"])
                episodes = _episodes(db, now - 86400, now, identifier)
        points: list[dict[str, Any]] = []
        for sample in samples[-MAX_BRAIN_POINTS:]:
            stamp, position = (
                _timestamp(sample.get("at")),
                _position(sample.get("position")),
            )
            if stamp is not None and position is not None:
                points.append(
                    {
                        "at": stamp,
                        "position": position,
                        "xp": _optional_int(sample.get("xp")),
                        "health": _optional_int(sample.get("health"), upper=100),
                        "objective": _code(sample.get("objective")),
                        "defeats": _optional_int(sample.get("defeats")),
                    }
                )
        points.sort(key=lambda point: point["at"])
        result_source = "brain_samples" if points else "unavailable"
        stored: list[dict[str, Any]] = []
        if identifier is not None:
            with self._lock:
                polled = list(self._brain_tracks.get(identifier, ()))
            if len(points) < 2 and len(polled) > len(points):
                points, result_source = [point.copy() for point in polled], "brain_poll"
            stored = self._history_points("brain", key, now)
            if stored and not points:
                result_source = "brain_poll"
        if not stored and not points:
            name = _name(telemetry.get("name")) if identifier is not None else key
            if name:
                stored = self._history_points("map", name.casefold(), now)
                if stored:
                    result_source = "world_map_samples"
        if stored:
            points = stored + [
                point for point in points if point["at"] > stored[-1]["at"]
            ]
        if not points:
            name = _name(telemetry.get("name")) if identifier is not None else key
            if name:
                # Populate the first position if a bot details page opens before overview.
                self._feeds()
                with self._lock:
                    for frame in self._map_history:
                        match = frame.bots.get(name.casefold())
                        if match is not None:
                            points.append(
                                {
                                    "at": frame.at,
                                    "position": match.position,
                                    "xp": None,
                                    "health": None,
                                    "objective": None,
                                }
                            )
                if points:
                    result_source = "world_map_samples"
            if not points:
                stamp, position = (
                    _timestamp(telemetry.get("last_observation")),
                    _position(telemetry.get("position")),
                )
                if stamp is not None and position is not None:
                    points.append(
                        {
                            "at": stamp,
                            "position": position,
                            "xp": _optional_int(telemetry.get("xp")),
                            "health": _optional_int(telemetry.get("health"), upper=100),
                            "objective": _code(telemetry.get("objective")),
                        }
                    )
                    result_source = "brain_last"
        # Never imply a straight route across a large location or observation gap.
        gap_time = 120 if result_source == "world_map_samples" else 20
        for previous, current in pairwise(points):
            before, after = previous["position"], current["position"]
            current["break_before"] = (
                before[2] != after[2]
                or current["at"] - previous["at"] > gap_time
                or max(abs(before[0] - after[0]), abs(before[1] - after[1])) > 80
            )
        return {
            "bot": bot,
            "source": result_source,
            "storage": (
                "monitor_history"
                if stored
                else "memory"
                if len(points) > 1
                else "single_observation"
                if points
                else "unavailable"
            ),
            "points": points,
            "sampled_at": now,
            "episodes": episodes,
        }
