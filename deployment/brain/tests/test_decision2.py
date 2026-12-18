import asyncio
import json
from pathlib import Path
from unittest.mock import AsyncMock

import pytest
from test_protocol import observation

from canary_brain.controller import Controller
from canary_brain.decision2 import (
    ALIAS,
    Decision2,
    Decision2Config,
    OrderRouter,
    proposal,
)
from canary_brain.protocol import Observation
from canary_brain.provider import DialogueRoute, Proposal
from canary_brain.store import BudgetExceeded, Store


def packet():
    data = observation()
    data["mode"] = "active"
    data["messages"] = [
        {"id": "order", "channel": "brain", "player_id": 9, "text": "Me segue."}
    ]
    for act in ["follow", "hold"]:
        data["actions"].append(
            {"id": act, "action": act, "description": "PRIVATE", "ttl_ms": 5000}
        )
    return data


def answers():
    return {
        "answers": [
            {"type": "predicate", "name": "plan", "probability": 0.1},
            {"type": "predicate", "name": "sequence", "probability": 0.1},
            {"type": "predicate", "name": "actionable", "probability": 0.9},
            {
                "type": "choice",
                "name": "action",
                "choice": "follow",
                "confidence": 0.9,
                "probabilities": [
                    {"value": k, "probability": p}
                    for k, p in (("follow", 0.9), ("hold", 0.04), ("resupply", 0.06))
                ],
            },
        ]
    }


def controller(tmp_path, mode):
    config = Decision2Config(mode=mode, configuration_sha256="a" * 64)
    model = AsyncMock()
    model.decide.return_value = "continue"
    model.route_dialogue.return_value = DialogueRoute("act", "hold", 0.95, "Esperar.")
    model.converse.return_value = Proposal("continue", "OK", "low")
    store = Store(tmp_path / "state.db")
    d = Decision2(store, None, gateway=config.gateway())
    d._request = AsyncMock(return_value=answers())
    sent = []
    c = Controller(
        store, model, sent.append, mode="active", orders=OrderRouter(config, d)
    )
    return c, d._request, model, sent


def intents(sent):
    return [
        p["candidate_id"]
        for p in sent
        if p.get("type") == "intent" and p["candidate_id"] != "continue"
    ]


@pytest.mark.parametrize(
    ("mode", "expected"), [("shadow", "hold"), ("active", "follow")]
)
async def test_route_and_minimal_payload(tmp_path, mode, expected, capsys):
    c, request, luna, sent = controller(tmp_path, mode)
    await c.handle(packet())
    await c.drain()
    assert intents(sent) == [expected]
    assert luna.route_dialogue.await_count == int(mode == "shadow")
    request.assert_awaited_once()
    endpoint, body, _ = request.await_args.args
    assert endpoint == "decisions" and body["model"] == ALIAS
    state = body["input"][0]["content"][0]["data"]
    assert set(state) == {"message", "offered"} and state["message"] == "Me segue."
    assert set(state["offered"]) == {"follow", "hold", "resupply"}
    assert "PRIVATE" not in json.dumps(body)
    assert (
        "shadow differ" if mode == "shadow" else "active proposal"
    ) in capsys.readouterr().out


@pytest.mark.parametrize(
    ("channel", "player", "text"),
    [
        ("pm", 9, "/brain Me segue."),
        ("local", 9, "vem"),
        ("party", 9, "siga"),
        ("brain", 8, "me segue"),
        ("brain", 9, "depois vem"),
        ("brain", 9, "planeje uma rota"),
        ("brain", 9, "x" * 301),
    ],
)
async def test_no_unrelated_chat(tmp_path, channel, player, text):
    c, request, _, _ = controller(tmp_path, "active")
    msg = packet()
    msg["messages"][0].update(channel=channel, player_id=player, text=text)
    await c.handle(msg)
    await c.drain()
    request.assert_not_called()


@pytest.mark.parametrize(
    ("idx", "change"),
    [
        (0, {"probability": 0.31}),
        (1, {"probability": True}),
        (2, {"probability": 0.69}),
        (3, {"confidence": float("nan")}),
        (3, {"choice": "hunt:1"}),
        (3, {"confidence": 0.69}),
        (3, {"probabilities": []}),
    ],
)
def test_bad_answer(idx, change):
    data = answers()
    data["answers"][idx].update(change)
    assert proposal(data, Observation.model_validate(packet())) is None


@pytest.mark.parametrize("fault", [TimeoutError, BudgetExceeded])
async def test_fallback_and_budget(tmp_path, fault):
    c, request, luna, sent = controller(tmp_path, "active")
    request.side_effect = fault("blocked")
    await c.handle(packet())
    await c.drain()
    if fault is BudgetExceeded:
        luna.route_dialogue.assert_not_called()
        assert not intents(sent)
    else:
        assert intents(sent) == ["hold"]


@pytest.mark.parametrize(
    "change", ["leader", "generation", "superseded", "lease", "offer"]
)
@pytest.mark.parametrize("fallback", [False, True])
async def test_obsolete_order_gets_only_an_empty_ack(tmp_path, change, fallback):
    c, request, _, sent = controller(tmp_path, "active")
    ready = asyncio.Event()

    async def slow(*a, **kw):
        await ready.wait()
        if fallback:
            raise TimeoutError
        return answers()

    request.side_effect = slow
    await c.handle(packet())
    await asyncio.sleep(0)
    updated = packet()
    if change == "leader":
        updated["party"]["leader_id"] = 10
    elif change == "generation":
        updated["objective_generation"] += 1
    elif change == "lease":
        updated["lease"] = "another"
    elif change == "offer":
        updated["actions"] = updated["actions"][:2]
    else:
        updated["messages"].append({**updated["messages"][0], "id": "newer"})
    await c.handle(updated)
    ready.set()
    await c.drain()
    assert not intents(sent)
    assert [p["text"] for p in sent if p["type"] == "reply"] == [""]
    assert not c.store.get("memory", "7:9")


async def test_shadow_budget_denial_preserves_primary_status(tmp_path):
    c, request, _, sent = controller(tmp_path, "shadow")
    request.side_effect = BudgetExceeded("limit")
    await c.handle(packet())
    await c.drain()
    assert intents(sent) == ["hold"]
    assert not c.store.get("budget_stop", "7")
    assert "fallback" not in c.store.get("status", "7")


def test_native_channel_is_not_inferred_from_text():
    folder = Path(__file__).resolve().parents[3] / "src/creatures/players/bot"
    source = (folder / "bot_brain.cpp").read_text()
    assert source.count("BrainMessageSource::SlashCommand") == 3
    assert 'source == BrainMessageSource::SlashCommand ? "brain" : "pm"' in source
    assert (
        "BrainMessageSource::SlashCommand" not in (folder / "bot_chat.cpp").read_text()
    )
    assert (
        "BrainMessageSource source = BrainMessageSource::Chat"
        in (folder / "bot_engine_impl.hpp").read_text()
    )
