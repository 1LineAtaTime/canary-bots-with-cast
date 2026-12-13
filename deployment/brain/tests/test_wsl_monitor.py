import importlib.util
import json
import shutil
import subprocess
import sys
from datetime import UTC, datetime
from pathlib import Path

import pytest

from canary_brain.population_census import COUNTERS, parse_census


def test_wsl_monitor_install_loads_only_adjacent_parser(tmp_path):
    root = Path(__file__).resolve().parents[2]
    installed = tmp_path / "bin"
    installed.mkdir()
    script = installed / "monitor-population.py"
    shutil.copyfile(root / "wsl" / script.name, script)
    shutil.copyfile(
        root / "brain/src/canary_brain/population_census.py",
        installed / "population_census.py",
    )
    settings = tmp_path / "config"
    settings.mkdir()
    (settings / "worker.json").write_text('{"provider":"litellm"}')
    (settings / "server.json").write_text("{}")
    target = tmp_path / "monitor"
    subprocess.run(
        [
            sys.executable,
            "-E",
            "-S",
            "-B",
            str(script),
            "--directory",
            str(target),
            "--prepare",
        ],
        cwd=tmp_path,
        check=True,
        timeout=10,
    )
    assert json.loads((target / "worker-public.json").read_text()) == {
        "provider": "litellm"
    }


@pytest.mark.parametrize(
    "counts",
    [
        (0, 0, 0, 0, 0, 0, 0, 0, 0),  # empty world
        (500, 500, 0, 500, 0, 0, 0, 0, 0),  # no anchors
        (500, 500, 1, 499, 1, 0, 1, 2, 1),  # two real viewers of one bot
        (500, 500, 1, 499, 1, 0, 0, 0, 1),  # synthetic camera only
        (500, 0, 0, 0, 1, 1, 0, 0, 1),  # materialized during startup
    ],
)
def test_native_population_projects_each_counter_independently(counts):
    message = " ".join(
        f"{name}={value}" for name, value in zip(COUNTERS, counts, strict=True)
    )
    census = parse_census("[BotPopulation] v2 " + message)
    assert census and census["version"] == 2 and census["available"]
    assert tuple(census[name] for name in COUNTERS) == counts


@pytest.fixture
def monitor():
    path = Path(__file__).resolve().parents[2] / "wsl" / "monitor-population.py"
    spec = importlib.util.spec_from_file_location("monitor_population", path)
    assert spec and spec.loader
    monitor = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(monitor)
    return monitor


def test_progress_receipt_tracks_current_start_and_survives_tail_rotation(
    tmp_path, monkeypatch, monitor
):
    now = datetime(2026, 12, 1, 12, 0, 30, tzinfo=UTC).timestamp()
    monkeypatch.setattr(monitor.time, "time", lambda: now)
    prefix = "2026-12-01T12:00:"
    body = "[2026-12-01 12:00:10.001] [info] [ProgressSave] guid=65001 level=157"
    latest = f"{prefix}10.000000000Z {body} xp=720"
    overlap = f"{prefix}14Z unrelated log"
    logs = [
        latest,
        f"{prefix}08Z {body} xp=700",
        f"{prefix}11Z {body.replace('65001', '65002')} xp=740",
        f"{prefix}12Z {body} xp=740 FAILED",
        f"{prefix}13Z sensitive text {body} xp=780",
        f"{prefix}31Z {body} xp=820",
        overlap,
    ]
    target = tmp_path / "progress-65001.json"
    monitor.publish_progress(tmp_path, "\n".join(logs), now - 30)
    assert json.loads(target.read_text()) == {
        "started_at": now - 30,
        "through": now - 16,
        "saved_at": now - 20,
        "xp": 720,
    }
    # No receipts in this tail. Continuous coverage keeps the previous one.
    monitor.publish_progress(tmp_path, overlap + f"\n{prefix}18Z next", now - 30)
    assert json.loads(target.read_text())["xp"] == 720
    monitor.publish_progress(tmp_path, f"{prefix}25Z after gap", now - 30)
    assert not target.exists()
    monitor.publish_progress(tmp_path, latest, now - 30)
    monitor.publish_progress(tmp_path, latest + "\n" + overlap, now - 19)
    assert not target.exists()


def test_population_collector_publishes_only_selected_timestamp_and_census(
    monkeypatch, monitor
):
    latest = "2026-12-01T12:00:00Z"
    now = datetime(2026, 12, 1, 12, 0, 1, tzinfo=UTC).timestamp()
    monkeypatch.setattr(monitor.time, "time", lambda: now)
    census = "[BotPopulation] v2 registered=500 active=500 awake=1 hibernated=499 materialized=1 humans=1 watched_bots=0 viewers=0 anchors=2"
    logs = [
        f"{latest} unrelated prefix {census}",
        "2026-12-01T12:00:01Z [BotHibernation] 0 bots: hibernated=0 awake=0",
        "2026-12-01T13:00:00Z [BotPopulation] v2 unavailable",
    ]
    monkeypatch.setattr(monitor, "container_call", lambda *_: "\n".join(logs))
    previous = monitor.native_census()
    assert previous == f"{latest} {census}\n"
    logs.pop(0)  # The last native line scrolls out of the Docker tail.
    assert monitor.native_census(previous) == previous
    logs.clear()
    assert monitor.native_census(previous) == previous
    logs.append("2026-12-01T12:00:01Z [BotPopulation] v2 unavailable")
    outage = monitor.native_census(previous)
    assert outage == "2026-12-01T12:00:01Z [BotPopulation] v2 unavailable\n"
    logs[:] = ["2026-12-01T12:00:02Z [BotHibernation] 0 bots: hibernated=0 awake=0"]
    assert monitor.native_census(outage) == outage
    now += 121
    assert monitor.native_census(outage) == logs[0] + "\n"
    logs.clear()
    assert monitor.native_census() == ""


@pytest.mark.parametrize(
    "fields",
    [
        "registered=3 active=4 awake=4 hibernated=0 materialized=0 humans=0 watched_bots=0 viewers=0 anchors=0",
        "registered=3 active=3 awake=3 hibernated=1 materialized=0 humans=0 watched_bots=0 viewers=0 anchors=0",
        "registered=3 active=3 awake=3 hibernated=0 materialized=0 humans=0 watched_bots=1 viewers=1 anchors=1",
        "registered=3 active=3 awake=3 hibernated=0 materialized=2 humans=0 watched_bots=2 viewers=1 anchors=2",
        "registered=3 active=3 awake=3 hibernated=0 materialized=2 humans=1 watched_bots=1 viewers=1 anchors=1",
        "registered=3 active=3 awake=3 hibernated=0 materialized=0 humans=0 watched_bots=0 viewers=0 anchors=1",
        "registered=0",
        "unavailable extra",
        "registered=-1",
    ],
)
def test_population_parser_rejects_partial_or_inconsistent_counts(fields):
    assert parse_census(f"[BotPopulation] v2 {fields}") is None


def test_monitor_detects_retreat_stall_despite_xp_and_brief_renewal():
    path = Path(__file__).resolve().parents[2] / "wsl" / "monitor-bot.py"
    spec = importlib.util.spec_from_file_location("monitor_bot", path)
    assert spec and spec.loader
    monitor = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(monitor)
    rows = [
        {
            "timestamp": t,
            "world": "a",
            "worker_alive": True,
            "observation_age_seconds": 1,
            "running": True,
            "objective": "follow" if t == 150 else "retreat",
            "position": [100 + t % 2, 100, 7],
            "xp": 1000 + t,
        }
        for t in range(0, 301, 30)
    ]
    assert monitor.assess(rows) == "suspected_retreat_navigation_stall_5_minutes"
    rows[-1]["position"] = [105, 100, 7]
    assert monitor.assess(rows) == "progress_observed"
