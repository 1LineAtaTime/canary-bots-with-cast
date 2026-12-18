"""Exercise the logon checker without access to Docker or live endpoints."""

import subprocess
from types import SimpleNamespace
from unittest.mock import Mock

import autostart as boot
import pytest


@pytest.fixture
def clock(monkeypatch):
    now = [0]
    monkeypatch.setattr(
        boot,
        "time",
        SimpleNamespace(
            monotonic=lambda: now[0],
            sleep=lambda delay: now.__setitem__(0, now[0] + delay),
        ),
    )
    monkeypatch.setattr(boot, "docker", Mock(side_effect=AssertionError))
    monkeypatch.setattr(boot, "endpoints_ready", Mock(return_value=True))
    monkeypatch.setattr(boot, "urlopen", Mock(side_effect=AssertionError))
    return now


def healthy():
    return {
        name: (name, "unless-stopped", {"Status": "running", "Error": ""})
        for name in boot.DEPENDENCIES
    }


def test_slow_desktop_then_delayed_login_and_brain(clock, monkeypatch):
    def inventory():
        if clock[0] < 1140:
            raise FileNotFoundError
        if clock[0] == 1140:
            raise subprocess.TimeoutExpired("docker", 35)
        return healthy()

    monkeypatch.setattr(boot, "inspect_project", inventory)
    boot.endpoints_ready.side_effect = [False, True, True]
    from unittest.mock import MagicMock

    response = MagicMock()
    response.__enter__.return_value.status = 200
    boot.urlopen.side_effect = [OSError(), response]
    assert boot.wait_until_ready() == 0
    assert clock[0] == 1155
    boot.docker.assert_not_called()


@pytest.mark.parametrize("role", ["monitor", "monitor-snapshot", "eve", "database"])
def test_missing_service_is_not_ready(clock, monkeypatch, role):
    services = healthy()
    del services[role]
    monkeypatch.setattr(boot, "inspect_project", lambda: services)
    assert boot.wait_until_ready(15) == 1
    assert clock[0] == 15
    boot.docker.assert_not_called()


def test_respect_manual_stop_and_order(clock, monkeypatch):
    services = healthy()
    services["database"][2].update(Status="exited")
    services["game"][2].update(Status="exited", Error="mount unavailable")
    monkeypatch.setattr(boot, "inspect_project", lambda: services)
    assert boot.wait_until_ready(10) == 1
    boot.docker.assert_not_called()
    services["database"][2].update(Status="running")
    boot.docker.side_effect = None
    boot.docker.return_value.returncode = 0
    assert boot.wait_until_ready(5) == 1
    boot.docker.assert_called_once_with("start", "game")


def test_only_expected_services(clock):
    assert set(boot.DEPENDENCIES) == {
        "database",
        "game",
        "brain",
        "web",
        "eve",
        "monitor",
        "monitor-snapshot",
        "litellm",
        "litellm-decisions",
        "litellm-db",
        "litellm-redis",
    }


def test_ambiguous_service_rejected(clock):
    boot.docker.side_effect = [
        SimpleNamespace(returncode=0, stdout="a b"),
        SimpleNamespace(
            returncode=0, stdout='["game","a","always",{}]\n["game","b","always",{}]'
        ),
    ]
    with pytest.raises(ValueError, match="Ambiguous"):
        boot.inspect_project()
