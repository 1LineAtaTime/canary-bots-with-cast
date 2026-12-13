"""Fail closed on incomplete WSL release evidence. No Docker or database writes."""

from __future__ import annotations

import re
import sys
from datetime import datetime
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "brain/src/canary_brain"))
from population_census import choose_census

UNCERTAIN = re.compile(
    r"SHUTDOWN_SAVE_FAILED|saveAllStates: DB query failed|\b[A-Z][A-Z0-9_]*_UNCERTAIN\b"
    r"|\[DANGER\] (?:shutdown|load failed|failed)\b"
    r"|commit failed[^\n]*outcome uncertain|financial transaction is awaiting reconciliation"
    r"|uncertain (?:commit|transaction)|(?:commit|transaction) (?:outcome )?(?:is )?uncertain",
    re.IGNORECASE,
)


def timestamped(logs: str):
    for line in logs.splitlines():
        stamp, _, message = line.partition(" ")
        if not stamp.endswith("Z"):
            continue
        try:
            at = datetime.fromisoformat(stamp).timestamp()
        except (ValueError, OverflowError, OSError):
            continue
        yield at, message


def quiet_world(
    logs: str,
    *,
    after: float,
    now: float,
    target: int,
    online: int,
    livestream_viewers: int,
) -> dict:
    """Caller holds the new-login barrier and checks sockets on both sides."""
    sample = choose_census(timestamped(logs), now)
    if sample is None:
        raise ValueError("missing native census")
    at, counts, _ = sample
    if (
        at <= after
        or not 0 <= now - at <= 30
        or not counts["available"]
        or counts["version"] != 2
    ):
        raise ValueError("need a fresh v2 census after draining")
    if (
        counts["humans"] != 0
        or counts["viewers"] != 0
        or counts["watched_bots"] != 0
        or livestream_viewers != 0
    ):
        raise ValueError("players or spectators present")
    if target <= 0 or counts["active"] != target or online != target:
        raise ValueError("unexpected active population")
    if UNCERTAIN.search(logs):
        raise ValueError("transaction or save needs investigation")
    return {"at": at, "population": counts, "online": online}


def shutdown_evidence(logs: str, *, after: float, state: dict) -> dict:
    """Only signals from this shutdown can establish success."""
    if (
        not isinstance(state, dict)
        or state.get("Running") is not False
        or state.get("ExitCode") != 0
        or state.get("OOMKilled") is not False
        or state.get("Error")
    ):
        raise ValueError("abnormal game exit")
    messages = "\n".join(message for at, message in timestamped(logs) if at >= after)
    if UNCERTAIN.search(messages):
        raise ValueError("transaction or save needs investigation")
    # Bot state is written once by the shutdown event. Player saves can
    # retry within that shutdown. Do not reuse either from a prior signal.
    _, signal, messages = messages.rpartition(
        "SIGTERM received, shutting game server down"
    )
    bots = re.findall(r"saveAllStates: saved (\d+)\b", messages)
    results = re.findall(
        r"Server saved (\d+) players|Server save completed with (\d+) failed writes",
        messages,
    )
    if (
        not signal
        or not results
        or not results[-1][0]
        or int(results[-1][0]) == 0
        or not bots
        or int(bots[-1]) == 0
    ):
        raise ValueError("final player and bot save unconfirmed")
    return {"attempts": len(results), "players": int(results[-1][0])}


def final_save(
    logs: str,
    *,
    after: float,
    state: dict,
    observed: tuple[int, int],
    persisted: tuple[int, int],
) -> dict:
    evidence = shutdown_evidence(logs, after=after, state=state)
    if (
        len(observed) != 2
        or len(persisted) != 2
        or min(observed) <= 0
        or any(a < b for a, b in zip(persisted, observed, strict=True))
    ):
        raise ValueError("missing or regressing level or experience")
    return {
        **evidence,
        "level": persisted[0],
        "xp": persisted[1],
    }


def verified_images(actual: dict, expected: dict) -> None:
    required = {"game", "brain", "web", "monitor", "monitor-snapshot", "database"}
    if (
        set(expected) != required
        or actual != expected
        or not all(
            isinstance(v, str) and re.fullmatch("sha256:[0-9a-f]{64}", v)
            for v in expected.values()
        )
    ):
        raise ValueError("expected exact image IDs of all pilot services")
