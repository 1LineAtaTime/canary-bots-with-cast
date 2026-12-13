"""Release signals for the isolated rehearsal and the live window."""

import pytest
from release_checks import final_save, quiet_world, verified_images

STAMP = "2026-12-12T00:00:20.000000001Z "
CENSUS = (
    STAMP + "[BotPopulation] v2 registered=120 active=100 awake=3 hibernated=97 "
    "materialized=3 humans=0 watched_bots=0 viewers=0 anchors=0"
)
WINDOW = {
    "after": 1797033619,
    "now": 1797033625,
    "target": 100,
    "online": 100,
    "livestream_viewers": 0,
}
SIGNAL = STAMP + "SIGTERM received, shutting game server down...\n"
BOTS = STAMP + "[BotEngine] saveAllStates: saved 100 bot states\n"
PLAYERS = STAMP + "Server saved 100 players in 100 milliseconds"
SAVED = SIGNAL + BOTS + PLAYERS
EXIT = {
    "after": WINDOW["after"],
    "state": {"Running": False, "ExitCode": 0, "OOMKilled": False},
    "observed": (155, 60689465),
    "persisted": (155, 60689466),
}


def test_use_active_population_and_last_save():
    assert quiet_world(CENSUS, **WINDOW)["population"]["registered"] == 120
    retried = (
        SIGNAL + BOTS + STAMP + "Server save completed with 1 failed writes\n" + PLAYERS
    )
    assert final_save(retried, **EXIT)["attempts"] == 2


@pytest.mark.parametrize(
    "update",
    [
        {"after": WINDOW["after"] + 1},
        {"now": WINDOW["now"] + 26},
        {"now": WINDOW["after"]},
        {"online": 101},
        {"target": 120},
        {"livestream_viewers": 1},
        {"livestream_viewers": None},
    ],
)
def test_window_uses_all_sources(update):
    with pytest.raises(ValueError):
        quiet_world(CENSUS, **(WINDOW | update))


@pytest.mark.parametrize(
    "logs",
    [
        "",
        CENSUS.replace("humans=0", "humans=1"),
        CENSUS.replace("viewers=0", "viewers=1"),
        CENSUS.replace("watched_bots=0", "watched_bots=1"),
        CENSUS + "\n" + STAMP + "MySQL commit failed [2013], outcome uncertain",
        CENSUS + "\n" + STAMP + "MARKET_ACCEPT_COMMIT_UNCERTAIN",
    ],
)
def test_stop_is_blocked(logs):
    with pytest.raises(ValueError):
        quiet_world(logs, **WINDOW)


@pytest.mark.parametrize(
    "warning",
    [
        "BANK_TRANSFER_UNCERTAIN",
        "HOUSE_AUCTION_UNCERTAIN house=23",
        "MARKET_REFUND_COMMIT_UNCERTAIN",
        "MARKET_COMMIT_UNCERTAIN",
        "MARKET_ACCEPT_COMMIT_UNCERTAIN",
    ],
)
def test_domain_warning_alone_blocks_both_gates(warning):
    log = "\n" + STAMP + "[error] " + warning
    with pytest.raises(ValueError):
        quiet_world(CENSUS + log, **WINDOW)
    with pytest.raises(ValueError):
        final_save(SAVED + log, **EXIT)


@pytest.mark.parametrize(
    "logs",
    [
        SIGNAL + BOTS,
        SIGNAL + PLAYERS,
        BOTS + PLAYERS,
        SAVED + "\n" + SIGNAL + PLAYERS,
        SAVED + "\n" + SIGNAL + BOTS,
        SAVED + "\n" + STAMP + "saveAllStates: saved 0 bot states",
        SAVED + "\n" + STAMP + "Server save completed with 1 failed writes",
        SAVED + "\n" + STAMP + "[DANGER] shutdown SQL queue did not drain",
        SAVED + "\n" + STAMP + "[DANGER] shutdown final drain unconfirmed; release blocked",
        SAVED + "\n" + STAMP + "[DANGER] failed script=1502 center=(100,100,5) version=3 attempt=3 op=snapshot",
        SAVED + "\n" + STAMP + "[DANGER] shutdown detected a failed or rejected danger write",
        SAVED + "\n" + STAMP + "[DANGER] load failed, keeping in-memory zones",
        SAVED + "\n" + STAMP + "SHUTDOWN_SAVE_FAILED",
        SAVED.replace("00:00:20", "00:00:01"),
    ],
)
def test_never_trust_a_partial_or_old_save(logs):
    with pytest.raises(ValueError):
        final_save(logs, **EXIT)


@pytest.mark.parametrize(
    "update",
    [
        {"persisted": (155, 60689464)},
        {"persisted": (154, 60689466)},
        {"observed": (0, 0)},
        {"state": {}},
        {"state": EXIT["state"] | {"ExitCode": 137}},
    ],
)
def test_require_progress_and_normal_exit(update):
    with pytest.raises(ValueError):
        final_save(SAVED, **(EXIT | update))


def test_exact_images_including_snapshot():
    roles = ["game", "web", "brain", "monitor", "monitor-snapshot", "database"]
    expected = {role: f"sha256:{i:064x}" for i, role in enumerate(roles)}
    verified_images(expected.copy(), expected)
    for role in roles:
        with pytest.raises(ValueError):
            verified_images(expected | {role: "sha256:" + "f" * 64}, expected)
        unpinned = expected | {role: "local:current"}
        with pytest.raises(ValueError):
            verified_images(unpinned, unpinned)
