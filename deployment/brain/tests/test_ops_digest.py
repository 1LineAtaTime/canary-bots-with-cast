"""Exercise the operational digest's application-log date contract without Docker."""

import importlib.util
from datetime import UTC, datetime, timedelta
from pathlib import Path
from unittest.mock import patch

import pytest

FILE = Path(__file__).resolve().parents[2] / "wsl/ops-digest.py"
SPEC = importlib.util.spec_from_file_location("ops_digest", FILE)
assert SPEC is not None and SPEC.loader is not None
DIGEST = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(DIGEST)


@pytest.mark.parametrize(
    ("stamp", "expected"),
    [
        ("2026-08-11 11:38:03", datetime(2026, 11, 8, 11, 38, 3)),
        ("2026-27-11 12:00:00", datetime(2026, 11, 27, 12)),
        ("2026-01-12 00:00:00", datetime(2026, 12, 1)),
        ("2026-31-12 23:59:59", datetime(2026, 12, 31, 23, 59, 59)),
    ],
)
def test_canary_logger_uses_year_day_month(stamp, expected):
    assert DIGEST.app_time(f"[{stamp}.123] [info] message") == expected


@pytest.mark.parametrize(
    ("docker_stamp", "app_stamp", "expected"),
    [
        (
            "2026-11-29T19:39:20.000Z",
            "2026-11-29 19:39:18",
            datetime(2026, 11, 29, 19, 39, 18),
        ),
        ("2026-12-01T00:00:03.000Z", "2026-12-01 00:00:00", datetime(2026, 12, 1)),
        ("2026-12-01T00:00:03.000Z", "2026-01-12 00:00:00", datetime(2026, 12, 1)),
    ],
)
def test_docker_timestamp_disambiguates_game_log_formats(
    docker_stamp, app_stamp, expected
):
    line = f"{docker_stamp} [{app_stamp}.123] [info] message"
    assert DIGEST.log_time(line) == expected


def test_invalid_application_month_is_rejected():
    assert DIGEST.app_time("[2026-01-13 00:00:00.000] [info] invalid") is None


def test_month_boundary_log_window_keeps_only_current_minute():
    lines = (
        "[2026-30-11 23:50:00.000] [error] old\n"
        "[2026-30-11 23:59:40.000] [info] failed=0\n"
        "[2026-01-12 00:00:00.000] [warning] current"
    )
    with patch.object(DIGEST, "run", return_value=(lines, "", 0)) as command:
        report, error = DIGEST.scan_logs(
            {"game": {"container": "fake-game"}}, "game", 60
        )
    assert error is None
    assert report["lines_in_window"] == 2
    assert report["error_lines"] == 0
    assert report["warning_lines"] == 1
    assert report["log_clock"]["newest_entry"] == "2026-12-01T00:00:00"
    assert command.call_args.args[0] == [
        "docker",
        "logs",
        "--timestamps",
        "--tail",
        "5000",
        "fake-game",
    ]


def test_worker_fatal_stderr_is_counted_using_docker_utc_time():
    stderr = "2026-11-08T12:03:07.198960060Z Companion service stopped: RuntimeError\n"
    with patch.object(DIGEST, "run", return_value=("", stderr, 0)):
        report, error = DIGEST.scan_logs(
            {"brain": {"container": "fake-brain"}}, "brain", 60
        )
    assert error is None
    assert report["error_lines"] == 1
    assert report["lines_in_window"] == 1
    assert report["log_clock"]["newest_entry"] == "2026-11-08T12:03:07.198960"


def test_unscannable_worker_failure_degrades_collector_instead_of_zero_errors():
    with patch.object(
        DIGEST, "run", return_value=("", "Companion service stopped: RuntimeError\n", 0)
    ):
        report, error = DIGEST.scan_logs(
            {"brain": {"container": "fake-brain"}}, "brain", 60
        )
    assert report is None
    assert "timestamp" in error


def healthy_report():
    return {
        "services": [
            {"service": "game", "state": "running", "health": "healthy", "restarts": 0}
        ],
        "warnings": [],
        "status": {"players_online": 997},
        "grizzle_live": {
            "xp": 100,
            "level": 2,
            "last_observation": datetime.now(UTC).timestamp(),
        },
        "grizzle_persisted": {"experience": 100, "level": 2},
    }


def test_persisted_read_failure_cannot_report_green():
    assert DIGEST.evaluate(healthy_report())["verdict"] == "GREEN"
    report = healthy_report()
    report["grizzle_persisted"] = None
    report["warnings"] = ["persisted player row unreadable: access denied"]
    assert DIGEST.evaluate(report)["verdict"] == "AMBER"


@pytest.mark.parametrize("key", ["last_observation", "xp", "level"])
def test_missing_live_progress_evidence_cannot_report_green(key):
    report = healthy_report()
    del report["grizzle_live"][key]
    assert DIGEST.evaluate(report)["verdict"] == "AMBER"


@pytest.mark.parametrize("state", ["created", "exited"])
def test_lens_off_does_not_degrade_the_core_digest(state):
    report = healthy_report()
    report["services"].extend(
        {"service": name, "state": state, "health": "none", "restarts": 4}
        for name in ("lens", "clickhouse")
    )
    result = DIGEST.evaluate(report)
    assert result["verdict"] == "GREEN"
    assert not result["lens_enabled"]


def test_enabled_lens_failure_is_a_telemetry_warning():
    report = healthy_report()
    report["services"].extend(
        [
            {"service": "lens", "state": "running", "health": "healthy"},
            {"service": "clickhouse", "state": "exited", "health": "none"},
        ]
    )
    result = DIGEST.evaluate(report)
    assert result["verdict"] == "AMBER"
    assert result["lens_enabled"]
    assert any("clickhouse" in action for action in result["next_actions"])


def test_historical_restarts_and_party_admission_guard_are_informational():
    report = healthy_report()
    report["window_seconds"] = 2700
    report["services"][0].update(restarts=2, uptime_seconds=86400)
    report["logs"] = {
        "game": {
            "error_lines": 0,
            "activity": {"capRefused": "35"},
        }
    }
    result = DIGEST.evaluate(report)
    assert result["verdict"] == "GREEN"
    assert any("35" in finding and "party" in finding for finding in result["findings"])


NATIVE_POPULATION = (
    "[BotPopulation] v2 registered=502 active=500 awake=0 hibernated=500 "
    "materialized=0 humans=0 watched_bots=0 viewers=0 anchors=0"
)
LEGACY_POPULATION = "[BotHibernation] 0 bots: hibernated=0 awake=0, 0 real players"


def scan_census(samples):
    now = datetime(2026, 12, 1, 20, tzinfo=UTC)
    lines = []
    for age, message in samples:
        stamp = (now - timedelta(seconds=age)).isoformat().replace("+00:00", "Z")
        # Simulates a rollback image whose local application clock is behind Docker.
        lines.append(f"{stamp} [2026-01-12 17:00:00.000] [info] {message}")
    with (
        patch.object(DIGEST.time, "time", return_value=now.timestamp()),
        patch.object(DIGEST, "run", return_value=("\n".join(lines), "", 0)),
    ):
        scan, error = DIGEST.scan_logs({"game": {"container": "fake"}}, "game", 60)
    assert error is None
    return scan


def test_native_census_survives_newer_legacy_zero_and_public_visibility():
    scan = scan_census([(30, NATIVE_POPULATION), (2, LEGACY_POPULATION)])
    report = healthy_report()
    report["status"]["players_online"] = 0
    # Isolate the population verdict from the rollback image's separate clock warning.
    report["logs"] = {"game": {"error_lines": 0, "census": scan["census"]}}
    result = DIGEST.evaluate(report)
    assert result["verdict"] == "GREEN"
    assert result["population"]["online"] == 0
    census = scan["census"]
    assert census["age_seconds"] == 30
    assert census["counts"]["registered"] == 502
    assert census["counts"]["hibernated"] == 500
    assert scan["save_health"]["tracked_bots"] == 500
    report["generated_at"] = "2026-12-01"
    assert "- hibernated: 500" in DIGEST.render(report)


def test_public_online_count_cannot_hide_an_empty_bot_roster():
    census = scan_census(
        [
            (
                1,
                (
                    "[BotPopulation] v2 registered=0 active=0 awake=0 hibernated=0 "
                    "materialized=0 humans=12 watched_bots=0 viewers=0 anchors=12"
                ),
            )
        ]
    )["census"]
    report = healthy_report()
    report["status"]["players_online"] = 12
    report["logs"] = {"game": {"error_lines": 0, "census": census}}
    assert DIGEST.evaluate(report)["verdict"] == "RED"
    assert any("zero active bots" in finding for finding in report["findings"])


@pytest.mark.parametrize(
    ("samples", "version", "state"),
    [
        ([(121, NATIVE_POPULATION), (0, LEGACY_POPULATION)], 1, "available"),
        ([(121, NATIVE_POPULATION)], 2, "stale"),
        (
            [(60, NATIVE_POPULATION), (1, "[BotPopulation] v2 unavailable")],
            2,
            "unavailable",
        ),
    ],
)
def test_expired_and_unavailable_censuses_do_not_fabricate_counts(
    samples, version, state
):
    scan = scan_census(samples)
    census = scan["census"]
    assert "tracked_bots" not in scan["save_health"]
    assert (census["version"], census["state"]) == (version, state)
    assert census["counts"].get("active") is None
    assert census["counts"].get("humans") is None
    if version == 1:
        assert census["counts"]["anchors"] == 0


def checkpoint_report(age=2, receipt="guid=65001 level=2 xp=100", live=(2, 108)):
    report = healthy_report()
    report["services"][0]["started_at"] = "2020-01-01T00:00:00Z"
    report["grizzle_live"].update(level=live[0], xp=live[1])
    report["grizzle_persisted"]["id"] = 65001
    at = datetime.now(UTC).timestamp() - age
    stamp = datetime.fromtimestamp(at, UTC)
    line = f"{stamp:%Y-%m-%dT%H:%M:%S.%fZ} [{stamp:%Y-%m-%d %H:%M:%S}.001] [info] [ProgressSave] {receipt} "
    with patch.object(DIGEST, "run", return_value=(line, "", 0)):
        scan, error = DIGEST.scan_logs({"game": {"container": "game"}}, "game", 2700)
    assert not error
    report["logs"] = {"game": scan}
    return report


def test_recent_commit_keeps_pending_progress_visible():
    report = DIGEST.evaluate(checkpoint_report())
    assert report["verdict"] == "GREEN"
    assert any("pending" in note for note in report["findings"])
    assert report["grizzle_persisted"]["experience"] == 100


@pytest.mark.parametrize(
    "age,receipt",
    [
        (46, "guid=65001 level=2 xp=100"),
        (-3, "guid=65001 level=2 xp=100"),
        (1, "guid=65002 level=2 xp=100"),
        (1, "guid=65001 level=3 xp=100"),
        (1, "guid=65001 level=2 xp=99"),
        (1, "guid=65001 level=2 xp=100 private text"),
    ],
)
def test_unproved_progress_is_amber(age, receipt):
    assert DIGEST.evaluate(checkpoint_report(age, receipt))["verdict"] == "AMBER"


@pytest.mark.parametrize("live", [(1, 108), (3, 99), (2, 99)])
def test_either_regression_remains_red(live):
    assert DIGEST.evaluate(checkpoint_report(live=live))["verdict"] == "RED"


def test_missing_brain_log_cannot_be_green_with_fresh_checkpoint():
    with patch.object(DIGEST, "run", return_value=("", "", 0)):
        scan, error = DIGEST.scan_logs({"brain": {"container": "b"}}, "brain", 2700)
    assert scan is None and "no evidence" in error
    report = checkpoint_report()
    report["warnings"].append(error)
    assert DIGEST.evaluate(report)["verdict"] == "AMBER"


@pytest.mark.parametrize("age,verdict", [(2, "GREEN"), (91, "AMBER"), (-5, "AMBER")])
def test_brain_pulse_is_independent_of_other_log_traffic(age, verdict):
    now = datetime.now(UTC)
    pulse = datetime.fromtimestamp(now.timestamp() - age, UTC)
    lines = f"{pulse:%Y-%m-%dT%H:%M:%S.%fZ} Brain worker loop active\n{now:%Y-%m-%dT%H:%M:%S.%fZ} unrelated"
    with patch.object(DIGEST, "run", return_value=(lines, "", 0)):
        scan, error = DIGEST.scan_logs({"brain": {"container": "b"}}, "brain", 2700)
    assert not error
    report = checkpoint_report()
    report["services"].append(dict(report["services"][0], service="brain"))
    report["logs"]["brain"] = scan
    assert DIGEST.evaluate(report)["verdict"] == verdict
    report["services"][1]["started_at"] = now.isoformat()
    assert DIGEST.evaluate(report)["verdict"] == "AMBER"


def test_receipt_must_follow_game_start_and_precede_observation():
    report = checkpoint_report()
    report["grizzle_live"]["last_observation"] -= 10
    assert DIGEST.evaluate(report)["verdict"] == "AMBER"
    report = checkpoint_report()
    report["services"][0]["started_at"] = datetime.now(UTC).isoformat()
    assert DIGEST.evaluate(report)["verdict"] == "AMBER"


@pytest.mark.parametrize(
    "role", ["game", "database", "brain", "monitor", "monitor-snapshot", "web"]
)
def test_pilot_exit_does_not_mask_production_health(role):
    token = "a1b2c3d4e5f67890"
    name = f"tibia-qa-{token}-{role}"
    for state, verdict in (("running", "GREEN"), ("exited", "RED")):
        lines = (
            f"canary-bots-wsl-game-1\tgame\t{state}\tstatus\t\t\n"
            f"{name}\t{name}\texited\tExited (0)\t{token}\t{role}\n"
        )
        with patch.object(DIGEST, "run", return_value=(lines, "", 0)) as run:
            services, error = DIGEST.compose_containers()
        assert not error
        assert list(services) == ["game"]
        assert all(
            k in run.call_args.args[0][-1]
            for k in ("canary.qa.pilot", "canary.qa.role")
        )
        report = healthy_report()
        report["services"][0]["state"] = services["game"]["state"]
        assert DIGEST.evaluate(report)["verdict"] == verdict


@pytest.mark.parametrize(
    "change",
    [
        {0: "another"},
        {1: "game"},
        {4: ""},
        {4: "a" * 15},
        {4: "b" * 16},
        {5: "brain"},
        {
            5: "other",
            0: "tibia-qa-" + "a" * 16 + "-other",
            1: "tibia-qa-" + "a" * 16 + "-other",
        },
    ],
)
def test_partial_pilot_identity_keeps_alarm(change):
    token = "a" * 16
    name = f"tibia-qa-{token}-game"
    parts = [name, name, "exited", "Exited (0)", token, "game"]
    for index, value in change.items():
        parts[index] = value
    with patch.object(DIGEST, "run", return_value=("\t".join(parts), "", 0)):
        services, error = DIGEST.compose_containers()
    assert not error
    assert services[parts[1]]["state"] == "exited"
