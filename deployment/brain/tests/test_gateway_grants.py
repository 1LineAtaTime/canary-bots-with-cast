"""Offline one-use budget authorizations. No network or provider credentials."""

import time
from concurrent.futures import ThreadPoolExecutor
from types import SimpleNamespace

import pytest

from canary_brain.gateway_policy import consume_grant, grant_path
from canary_brain.recording import digest


@pytest.fixture
def grant(tmp_path, monkeypatch):
    monkeypatch.setenv("CANARY_GRANT_DIR", str(tmp_path))
    ticket = "a" * 32 + ":" + str(int(time.time()) + 30)
    req = SimpleNamespace(
        headers={"x-canary-reservation": ticket},
        url=SimpleNamespace(path="/v1/responses", query=""),
    )
    payload = {"model": "fixture", "max_output_tokens": 256, "input": "Ação 雪"}
    marker = grant_path(tmp_path, ticket, "responses", "policy", payload)
    assert marker.name == digest([ticket, "responses", "policy", payload]) + ".grant"
    marker.touch()
    return req, payload, marker


@pytest.mark.parametrize(
    "case",
    ["missing", "expired", "altered", "endpoint", "configuration", "mount", "query"],
)
def test_reject_invalid_before_dispatch(grant, case, monkeypatch):
    req, body, marker = grant
    config = "policy"
    if case == "missing":
        req.headers.clear()
    elif case == "expired":
        monkeypatch.setattr(time, "time", lambda: 9999999999)
    elif case == "altered":
        body["max_output_tokens"] += 1
    elif case == "endpoint":
        req.url.path = "/decisions"
    elif case == "configuration":
        config = "other"
    elif case == "mount":
        monkeypatch.delenv("CANARY_GRANT_DIR")
    else:
        req.url.query = "other=value"
    with pytest.raises(ValueError):
        consume_grant(req, config, body)
    assert marker.is_file()


def test_exactly_one_concurrent_consumer(grant):
    req, body, marker = grant

    def consume(_):
        try:
            consume_grant(req, "policy", body)
            return True
        except ValueError:
            return False

    with ThreadPoolExecutor(max_workers=8) as pool:
        assert sum(pool.map(consume, range(24))) == 1
    assert not marker.exists()
