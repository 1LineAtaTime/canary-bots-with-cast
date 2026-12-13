"""Offline checks of SQL readiness, the actual game entry point and S1 journal."""

import importlib.util
import json
import os
import socket
import subprocess
from concurrent.futures import ThreadPoolExecutor
from datetime import UTC, datetime, timedelta
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import MagicMock, Mock

import pytest


def load(name):
    spec = importlib.util.spec_from_file_location(
        name, Path(__file__).with_name(name + ".py")
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


entry = load("game-entrypoint")
ops = load("ops-digest")
XML = b'<tsqp><serverinfo client="15.25"/><players online="100"/></tsqp>'
SECRET = "sample-not-for-logs"


@pytest.mark.parametrize(
    "failure",
    [None, "mysql_init", "mysql_real_connect", "mysql_query", "mysql_store_result"],
)
def test_query_must_complete_against_game_database(monkeypatch, failure):
    lib = MagicMock()
    lib.mysql_query.return_value = 0
    if failure:
        getattr(lib, failure).return_value = 1 if failure == "mysql_query" else 0
    monkeypatch.setattr(entry.ctypes, "CDLL", Mock(return_value=lib))
    monkeypatch.setenv("MARIADB_PASSWORD", SECRET)
    assert entry.database_ready() is (failure is None)
    if failure != "mysql_init":
        connection = lib.mysql_init.return_value
        lib.mysql_real_connect.assert_called_once_with(
            connection,
            b"database",
            b"canary",
            SECRET.encode(),
            b"canary",
            3306,
            None,
            0,
        )
        lib.mysql_close.assert_called_once_with(connection)
        if failure != "mysql_real_connect":
            lib.mysql_query.assert_called_once_with(connection, b"SELECT 1")
    if not failure:
        lib.mysql_free_result.assert_called_once_with(
            lib.mysql_store_result.return_value
        )


def test_game_only_executes_after_recovery(tmp_path, monkeypatch, capsys):
    monkeypatch.chdir(tmp_path)
    Path("config.lua.dist").write_text("-- sample")
    monkeypatch.setenv("MARIADB_PASSWORD", SECRET)
    clock = Mock(monotonic=lambda: 0)
    monkeypatch.setattr(entry, "time", clock)
    probe = Mock(
        side_effect=[
            subprocess.TimeoutExpired("probe", 3),
            SimpleNamespace(returncode=1),
            SimpleNamespace(returncode=0),
        ]
    )
    monkeypatch.setattr(subprocess, "run", probe)
    start = Mock(
        side_effect=lambda *args: probe.call_count == 3 or pytest.fail("early game")
    )
    monkeypatch.setattr(os, "execv", start)
    entry.main()
    start.assert_called_once_with("/canary/canary", ["/canary/canary"])
    for call in probe.call_args_list:
        assert SECRET not in repr(call)
        assert call.args[0][-1] == "--check-database"
        assert call.kwargs["timeout"] == 3
        assert call.kwargs["stderr"] == subprocess.DEVNULL
    assert capsys.readouterr().out.splitlines() == [
        "[DatabaseReady] waiting",
        "[DatabaseReady] ready attempts=3",
    ]


def test_query_deadline_is_shared_across_timeouts(monkeypatch):
    now = [0.0]

    def advance(seconds):
        now[0] += seconds

    def slow(*args, timeout, **kwargs):
        advance(timeout)
        raise subprocess.TimeoutExpired("probe", timeout)

    monkeypatch.setattr(
        entry, "time", SimpleNamespace(monotonic=lambda: now[0], sleep=advance)
    )
    probe = Mock(side_effect=slow)
    monkeypatch.setattr(subprocess, "run", probe)
    with pytest.raises(SystemExit, match="timeout attempts=2"):
        entry.wait_for_database(timeout=5)
    assert now[0] == 5
    assert [call.kwargs["timeout"] for call in probe.call_args_list] == [3, 1]


@pytest.fixture
def journal(tmp_path):
    pytest.importorskip("fcntl")
    return tmp_path / "status.jsonl"


def rows(path):
    return [json.loads(line) for line in path.read_text().splitlines()]


@pytest.mark.parametrize(
    "parts, outcome, reason",
    [
        ([XML[:15], XML[15:]], "valid", None),
        ([b""], "invalid", "empty"),
        ([XML[:-4], b""], "invalid", "truncated"),
        ([b"<tsqp><broken></tsqp>"], "invalid", "invalid_xml"),
        ([XML.replace(b"100", b"-1")], "invalid", "invalid_online"),
        (
            [XML.replace(b"client=", b'uptime="-1" client=')],
            "invalid",
            "invalid_counter",
        ),
        ([XML.replace(b"online=", b'peak="-2" online=')], "invalid", "invalid_counter"),
        ([XML.replace(b"online=", b'max="NaN" online=')], "invalid", "invalid_counter"),
        (
            [XML.replace(b"</tsqp>", b'<monsters total="-3"/></tsqp>')],
            "invalid",
            "invalid_counter",
        ),
        ([XML.replace(b"15.25", b"15.24")], "invalid", "unexpected_protocol"),
        ([TimeoutError()], "unavailable", "timeout"),
        ([ConnectionResetError(SECRET)], "unavailable", "socket"),
    ],
)
def test_sample_is_written_once_even_on_invalid_reply(
    monkeypatch, journal, parts, outcome, reason
):
    conn = MagicMock()
    conn.__enter__.return_value = conn
    conn.recv.side_effect = parts
    dial = Mock(return_value=conn)
    monkeypatch.setattr(socket, "create_connection", dial)
    status, error = ops.sample_status(17173, journal)
    assert dial.call_count == conn.sendall.call_count == 1
    assert error == reason
    assert (status is not None) == (outcome == "valid")
    (row,) = rows(journal)
    assert SECRET not in journal.read_text() and "<tsqp>" not in journal.read_text()
    assert journal.stat().st_mode & 0o777 == 0o600
    assert datetime.fromisoformat(row["at"]).tzinfo == UTC
    assert row["port"] == 17173 and row["duration_ms"] >= 0
    assert row["outcome"] == outcome and row.get("reason") == reason
    assert row.get("online") == (100 if outcome == "valid" else None)


def test_no_journal_by_default(monkeypatch, tmp_path):
    monkeypatch.chdir(tmp_path)
    monkeypatch.setattr(ops, "native_status", Mock(return_value=(None, "socket")))
    assert ops.sample_status(17173, None) == (None, "socket")
    assert not list(tmp_path.iterdir())


def test_overlapping_calls_do_not_retry_or_report_outage(monkeypatch, journal):
    probe = Mock(return_value=(None, "socket"))
    monkeypatch.setattr(ops, "native_status", probe)
    with ThreadPoolExecutor(max_workers=2) as pool:
        results = list(pool.map(lambda _: ops.sample_status(17173, journal), range(2)))
    assert sorted(error for _, error in results) == ["interval", "socket"]
    assert probe.call_count == 1
    assert [row["outcome"] for row in rows(journal)] == [
        "unavailable",
        "no_measurement",
    ]
    report = {
        "services": [],
        "status": None,
        "status_error": "interval",
        "warnings": [],
        "grizzle_live": {
            "last_observation": datetime.now(UTC).timestamp(),
            "xp": 100,
            "level": 2,
        },
        "grizzle_persisted": {"experience": 100, "level": 2},
    }
    assert ops.evaluate(report)["verdict"] == "AMBER"
    report["status_error"] = "socket"
    assert ops.evaluate(report)["verdict"] == "RED"


def test_interrupted_attempt_and_timer_gap_are_visible(monkeypatch, journal):
    now = [datetime.now(UTC)]
    monkeypatch.setattr(
        ops,
        "datetime",
        SimpleNamespace(now=lambda tz: now[0], fromisoformat=datetime.fromisoformat),
    )
    monkeypatch.setattr(
        ops, "time", SimpleNamespace(monotonic=lambda: now[0].timestamp())
    )
    probe = Mock(side_effect=[KeyboardInterrupt(), ({"players_online": 100}, None)])
    monkeypatch.setattr(ops, "native_status", probe)
    with pytest.raises(KeyboardInterrupt):
        ops.sample_status(17173, journal)
    now[0] += timedelta(seconds=5)
    assert ops.sample_status(17173, journal) == (None, "interval")
    now[0] += timedelta(seconds=90)
    assert ops.sample_status(17173, journal) == ({"players_online": 100}, None)
    lost, skipped, ok = rows(journal)
    assert lost["reason"] == "interrupted" and lost["duration_ms"] is None
    assert skipped["reason"] == "interval"
    assert ok["gap_seconds"] == 95 and ok["outcome"] == "valid"


def test_rotation_keeps_only_one_private_predecessor(monkeypatch, journal):
    monkeypatch.setattr(ops, "STATUS_JOURNAL_LIMIT", 18)
    for i in range(6):
        ops.append_sample(journal, {"id": i})
    previous = journal.with_name("status.jsonl.1")
    assert rows(previous) == [{"id": 2}, {"id": 3}]
    assert rows(journal) == [{"id": 4}, {"id": 5}]
    assert len(list(journal.parent.iterdir())) == 2


def test_later_failure_cannot_erase_the_observation(monkeypatch, journal):
    monkeypatch.setattr(ops, "native_status", Mock(return_value=(None, "socket")))
    monkeypatch.setattr(ops, "compose_containers", Mock(side_effect=TimeoutError))
    args = SimpleNamespace(
        status_port=17173, status_journal=journal, window_seconds=2700
    )
    with pytest.raises(TimeoutError):
        ops.build_digest(args)
    assert rows(journal)[0]["outcome"] == "unavailable"


def test_interrupted_completion_does_not_duplicate_result(monkeypatch, journal):
    monkeypatch.setattr(ops, "native_status", Mock(return_value=(None, "timeout")))
    ops.sample_status(17173, journal)
    lock = journal.with_name(journal.name + ".lock")
    lock.write_text(lock.read_text().strip())  # Simulate a kill just after fsync.
    ops.sample_status(17173, journal)
    assert [row["reason"] for row in rows(journal)] == ["timeout", "interval"]


def test_torn_lock_is_repaired_without_an_immediate_probe(monkeypatch, journal):
    probe = Mock(return_value=(None, "timeout"))
    monkeypatch.setattr(ops, "native_status", probe)
    journal.with_name(journal.name + ".lock").write_text("2026-01-0")
    ops.sample_status(17173, journal)
    ops.sample_status(17173, journal)
    assert [row["reason"] for row in rows(journal)] == [
        "damaged_reservation",
        "interval",
    ]
    probe.assert_not_called()


def test_torn_sample_preserved_and_interruption_visible(monkeypatch, journal):
    monkeypatch.setattr(ops, "native_status", Mock(side_effect=KeyboardInterrupt))
    with pytest.raises(KeyboardInterrupt):
        ops.sample_status(17173, journal)
    journal.write_text('{"at":')
    ops.sample_status(17173, journal)
    assert journal.with_name(journal.name + ".1").read_text() == '{"at":'
    assert [row["reason"] for row in rows(journal)] == ["interrupted", "interval"]
